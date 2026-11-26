/* gui_enchant.c - the screens of the enchanting table, the anvil and the beacon, as net_gui.c shows them over the
 * server's windows (gui_enchant.h): GuiEnchantment's book model, its offers in the standard galactic alphabet
 * (EnchantmentNameParts) and their tooltips, GuiRepair's background, cost line and name field, and GuiBeacon's power
 * buttons. The enchanting and repairing themselves are enchant.c; the containers are container.c. */
#include "gui_container.h"
#include "gui_enchant.h"
#include "textures.h"
#include "assets.h"          /* assets_generation */
#include "render_mobs.h"
#include "model_entity.h"
#include "entity.h"
#include "platform.h"
#include "tile_tick.h"       /* beacon_valid_effect */
#include <stdlib.h>
#include <string.h>

#define I18N_FMT1(key, a) i18n_fmt(key, a, NULL, NULL, NULL, NULL, NULL, NULL, NULL)

enum { IT_IRON_INGOT = 265, IT_GOLD_INGOT = 266, IT_DIAMOND = 264, IT_EMERALD = 388 };

/* ================================================================== standard galactic font / EnchantmentNameParts */
typedef int (*CharWidthFn)(int c);

static int g_sga_width[256], g_sga_ready;

static void sga_init(void) {
    static int sga_gen = -1;
    if (g_sga_ready && sga_gen == assets_generation()) return;   /* FontRenderer.onResourceManagerReload */
    sga_gen = assets_generation();
    g_sga_ready = 1;
    for (int i = 0; i < 256; i++) g_sga_width[i] = 6;
    int w, h;
    uint8_t *px = tex_pixels("textures/font/ascii_sga.png", &w, &h);
    if (px && w >= 16 && h >= 16) {   /* FontRenderer.readFontTexture */
        int ch = h / 16, cw = w / 16;
        float scale = 8.0f / (float)cw;
        for (int i = 0; i < 256; i++) {
            int col = i % 16, row = i / 16, x;
            for (x = cw - 1; x >= 0; x--) {
                int empty = 1;
                for (int y = 0; y < ch && empty; y++)
                    if (px[((row * ch + y) * w + col * cw + x) * 4 + 3]) empty = 0;
                if (!empty) break;
            }
            x++;
            g_sga_width[i] = (int)(0.5 + (double)((float)x * scale)) + 1;
        }
    }
    free(px);
    g_sga_width[32] = 4;
}

static int sga_char_width(int c) { return c == ' ' ? 4 : (c > 32 && c < 127 ? g_sga_width[c] : 0); }
static int std_char_width(int c) { return font_char_width((uint32_t)c); }

/* FontRenderer.sizeStringToWidth for plain text */
static int size_to_width(const char *s, int len, int width, CharWidthFn cw) {
    int j = 0, k = 0, l = -1;
    for (; k < len; k++) {
        if (s[k] == ' ') l = k;
        j += cw((unsigned char)s[k]);
        if (j > width) break;
    }
    return k != len && l != -1 && l < k ? l : k;
}

/* listFormattedStringToWidth (wrapFormattedStringToWidth + split) for plain text; returns the line count */
static int wrap_to_width(const char *s, int width, CharWidthFn cw, char lines[][128], int max_lines) {
    int n = 0;
    const char *p = s;
    for (;;) {
        int len = (int)strlen(p);
        int i = size_to_width(p, len, width, cw);
        if (i <= 0 && len > 0) i = 1;
        if (len <= i) {
            if (len > 0 || n == 0) { if (n < max_lines) snprintf(lines[n], 128, "%s", p); n++; }
            break;
        }
        if (n < max_lines) snprintf(lines[n], 128, "%.*s", i, p);
        n++;
        p += i + (p[i] == ' ' ? 1 : 0);
    }
    return n < max_lines ? n : max_lines;
}

static const char NAME_PARTS[] = "the elder scrolls klaatu berata niktu xyzzy bless curse light darkness fire air earth water "
    "hot dry cold wet ignite snuff embiggen twist shorten stretch fiddle destroy imbue galvanize enchant free limited "
    "range of towards inside sphere cube self other ball mental physical grow shrink demon elemental spirit animal "
    "creature beast humanoid undead fresh stale phnglui mglwnafh cthulhu rlyeh wgahnagl fhtagnbaguette";
static char g_parts[96][24];
static int g_nparts;
static JRandom g_name_rand;

static void name_parts_init(void) {
    if (g_nparts) return;
    const char *p = NAME_PARTS;
    while (*p && g_nparts < 96) {
        const char *e = strchr(p, ' ');
        int len = e ? (int)(e - p) : (int)strlen(p);
        snprintf(g_parts[g_nparts++], sizeof g_parts[0], "%.*s", len, p);
        if (!e) break;
        p = e + 1;
    }
}

/* EnchantmentNameParts.generateNewRandomName (wrapped with the standard font, at most two lines) */
static void generate_name(int width, char *out, int len) {
    name_parts_init();
    int count = jr_next_int_n(&g_name_rand, 2) + 3;
    char s[256] = "";
    for (int i = 0; i < count; i++) {
        if (i > 0) strncat(s, " ", sizeof s - strlen(s) - 1);
        strncat(s, g_parts[jr_next_int_n(&g_name_rand, g_nparts)], sizeof s - strlen(s) - 1);
    }
    char lines[8][128];
    int n = wrap_to_width(s, width, std_char_width, lines, 8);
    if (n >= 2) snprintf(out, (size_t)len, "%s %s", lines[0], lines[1]);
    else snprintf(out, (size_t)len, "%s", n ? lines[0] : "");
}

/* standardGalacticFontRenderer.drawSplitString */
static void sga_draw_split(const char *s, int x, int y, int wrap, uint32_t color) {
    sga_init();
    char lines[8][128];
    int n = wrap_to_width(s, wrap, sga_char_width, lines, 8);
    if ((color & 0xFC000000u) == 0) color |= 0xFF000000u;
    glEnable(GL_ALPHA_TEST);
    glColor4f((float)(color >> 16 & 255) / 255.0f, (float)(color >> 8 & 255) / 255.0f, (float)(color & 255) / 255.0f,
              (float)(color >> 24 & 255) / 255.0f);
    tex_bind("textures/font/ascii_sga.png");
    for (int l = 0; l < n; l++, y += FONT_HEIGHT) {
        float cx = (float)x, cy = (float)y;
        for (const char *p = lines[l]; *p; p++) {
            int c = (unsigned char)*p;
            if (c == ' ') { cx += 4.0f; continue; }
            if (c < 33 || c > 126) continue;
            int u = c % 16 * 8, v = c / 16 * 8, wd = g_sga_width[c];
            float f = (float)wd - 0.01f;
            glBegin(GL_TRIANGLE_STRIP);
            glTexCoord2f((float)u / 128.0f, (float)v / 128.0f); glVertex3f(cx, cy, 0);
            glTexCoord2f((float)u / 128.0f, ((float)v + 7.99f) / 128.0f); glVertex3f(cx, cy + 7.99f, 0);
            glTexCoord2f(((float)u + f - 1.0f) / 128.0f, (float)v / 128.0f); glVertex3f(cx + f - 1.0f, cy, 0);
            glTexCoord2f(((float)u + f - 1.0f) / 128.0f, ((float)v + 7.99f) / 128.0f); glVertex3f(cx + f - 1.0f, cy + 7.99f, 0);
            glEnd();
            cx += (float)wd;
        }
    }
    glColor4f(1, 1, 1, 1);
}

/* ================================================================== GuiEnchantment */
#define ENCH_TEX "textures/gui/container/enchanting_table.png"

void ench_view_init(EnchantView *v) {
    memset(v, 0, sizeof *v);
    jr_seed(&v->rand, (int64_t)(plat_time() * 1000000.0) ^ (int64_t)(intptr_t)v);
}

void ench_view_free(EnchantView *v) { stack_free(&v->last); }

static void enchant_draw_book(Game *g, EnchantView *x, float partial) {
    Model *book = model_get("ModelBook");
    if (!book) return;
    int sf = g->scale_factor > 0 ? g->scale_factor : 1;
    glPushMatrix();
    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glLoadIdentity();
    glViewport((g->scaled_width - 320) / 2 * sf, (g->scaled_height - 240) / 2 * sf, 320 * sf, 240 * sf);
    glTranslatef(-0.34f, 0.23f, 0.0f);
    glFrustum(-12.0, 12.0, -9.0, 9.0, 9.0, 80.0);          /* gluPerspective(90, 4/3, 9, 80) */
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glClear(GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glEnable(GL_CULL_FACE);
    rm_lighting(1);
    glTranslatef(0.0f, 3.3f, -16.0f);
    glScalef(5.0f, 5.0f, 5.0f);
    glRotatef(180.0f, 0.0f, 0.0f, 1.0f);
    tex_bind("textures/entity/enchanting_table_book.png");
    glRotatef(20.0f, 1.0f, 0.0f, 0.0f);
    float f4 = x->oopen + (x->open - x->oopen) * partial;
    glTranslatef((1.0f - f4) * 0.2f, (1.0f - f4) * 0.1f, (1.0f - f4) * 0.25f);
    glRotatef(-(1.0f - f4) * 90.0f - 90.0f, 0.0f, 1.0f, 0.0f);
    glRotatef(180.0f, 1.0f, 0.0f, 0.0f);
    float f5 = x->oflip + (x->flip - x->oflip) * partial + 0.25f;
    float f6 = x->oflip + (x->flip - x->oflip) * partial + 0.75f;
    f5 = (f5 - (float)floor_i(f5)) * 1.6f - 0.3f;
    f6 = (f6 - (float)floor_i(f6)) * 1.6f - 0.3f;
    if (f5 < 0.0f) f5 = 0.0f;
    if (f6 < 0.0f) f6 = 0.0f;
    if (f5 > 1.0f) f5 = 1.0f;
    if (f6 > 1.0f) f6 = 1.0f;
    glEnable(GL_NORMALIZE);
    model_render(book, NULL, 0.0f, f5, f6, f4, 0.0f, 0.0625f);
    glDisable(GL_NORMALIZE);
    rm_lighting(0);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glMatrixMode(GL_PROJECTION);
    glViewport(0, 0, g->display_width, g->display_height);
    glPopMatrix();
    glMatrixMode(GL_MODELVIEW);
    glPopMatrix();
    glEnable(GL_TEXTURE_2D);
    glColor4f(1, 1, 1, 1);
}

void ench_view_draw_bg(EnchantView *x, struct ContainerScreen *cs, Game *g, int mx, int my, float partial, int lapis) {
    Player *p = g->player;
    int left = cs->left, top = cs->top;
    tex_bind(ENCH_TEX);
    glColor4f(1, 1, 1, 1);
    gui_draw_tex(left, top, 0, 0, cs->xsize, cs->ysize);
    enchant_draw_book(g, x, partial);
    /* the client container's xpSeed is the server value & 0xFFFFFFF0 */
    jr_seed(&g_name_rand, (int64_t)(int32_t)((uint32_t)x->xp_seed & 0xFFFFFFF0u));
    for (int i = 0; i < 3; i++) {
        int n6 = left + 60, n7 = n6 + 20, row = top + 14 + 19 * i;
        tex_bind(ENCH_TEX);
        glColor4f(1, 1, 1, 1);
        int lvl = x->levels[i];
        if (lvl == 0) {
            gui_draw_tex(n6, row, 0, 185, 108, 19);
            continue;
        }
        char num[16], name[256];
        snprintf(num, sizeof num, "%d", lvl);
        int n9 = 86 - font_width(num);
        generate_name(n9, name, sizeof name);
        uint32_t color = 6839882;
        if (!((lapis >= i + 1 && p->xp_level >= lvl) || p->is_creative)) {
            gui_draw_tex(n6, row, 0, 185, 108, 19);
            gui_draw_tex(n6 + 1, row + 1, 16 * i, 239, 16, 16);
            sga_draw_split(name, n7, top + 16 + 19 * i, n9, (color & 0xFEFEFE) >> 1);
            color = 4226832;
        } else {
            int n11 = mx - (left + 60), n12 = my - row;
            if (n11 >= 0 && n12 >= 0 && n11 < 108 && n12 < 19) {
                gui_draw_tex(n6, row, 0, 204, 108, 19);
                color = 0xFFFF80;
            } else {
                gui_draw_tex(n6, row, 0, 166, 108, 19);
            }
            gui_draw_tex(n6 + 1, row + 1, 16 * i, 223, 16, 16);
            sga_draw_split(name, n7, top + 16 + 19 * i, n9, color);
            color = 8453920;
        }
        font_draw_shadow(num, (float)(n7 + 86 - font_width(num)), (float)(top + 16 + 19 * i + 7), color);
        glColor4f(1, 1, 1, 1);
    }
}

/* GuiEnchantment.drawScreen's tooltip over an offer: the clue, then outside creative the level requirement or the
 * lapis and level costs */
void ench_view_draw_tooltip(const EnchantView *x, struct ContainerScreen *cs, Game *g, int mx, int my, int lapis) {
    Player *p = g->player;
    if (!p) return;
    for (int i = 0; i < 3; i++) {
        int lvl = x->levels[i], clue = x->clue[i], wl = x->world_clue[i], cost = i + 1;
        if (!cs_point_in_region(cs, 60, 14 + 19 * i, 108, 17, mx, my) || lvl <= 0 || wl < 0 || !ench_exists(clue)) continue;
        char name[160], l0[256], l2[256], l3[256];
        const char *lines[4];
        int n = 0;
        ench_translated_name(clue, wl, name, sizeof name);
        snprintf(l0, sizeof l0, "\xC2\xA7" "f" "\xC2\xA7" "o%s", I18N_FMT1("container.enchant.clue", name));
        lines[n++] = l0;
        if (!p->is_creative) {
            lines[n++] = "";
            char num[16];
            if (p->xp_level < lvl) {
                snprintf(num, sizeof num, "%d", lvl);
                snprintf(l2, sizeof l2, "\xC2\xA7" "c%s", I18N_FMT1("container.enchant.level.requirement", num));
                lines[n++] = l2;
            } else {
                snprintf(num, sizeof num, "%d", cost);
                snprintf(l2, sizeof l2, "\xC2\xA7%c%s", lapis >= cost ? '7' : 'c',
                         cost == 1 ? i18n("container.enchant.lapis.one") : I18N_FMT1("container.enchant.lapis.many", num));
                snprintf(l3, sizeof l3, "\xC2\xA7" "7%s",
                         cost == 1 ? i18n("container.enchant.level.one") : I18N_FMT1("container.enchant.level.many", num));
                lines[n++] = l2;
                lines[n++] = l3;
            }
        }
        gui_draw_tooltip(g, lines, n, mx, my);
        break;
    }
}

int ench_view_row_at(struct ContainerScreen *cs, int mx, int my) {
    for (int i = 0; i < 3; i++) {
        int n6 = mx - (cs->left + 60), n7 = my - (cs->top + 14 + 19 * i);
        if (n6 >= 0 && n7 >= 0 && n6 < 108 && n7 < 19) return i;
    }
    return -1;
}

int ench_view_can_enchant(const EnchantView *v, Player *p, const ItemStack *item, const ItemStack *lapis, int row) {
    if (!p || row < 0 || row > 2) return 0;
    int n = row + 1, have = stack_empty(lapis) ? 0 : lapis->count;
    if (have < n && !p->is_creative) return 0;
    if (v->levels[row] <= 0 || stack_empty(item)) return 0;
    return (p->xp_level >= n && p->xp_level >= v->levels[row]) || p->is_creative;
}

/* GuiEnchantment.tickBook */
void ench_view_tick(EnchantView *x, const ItemStack *item) {
    if (!st_equal(item, &x->last)) {
        stack_free(&x->last);
        x->last = stack_copy(item);
        do {
            int a = jr_next_int_n(&x->rand, 4);
            int b = jr_next_int_n(&x->rand, 4);
            x->flip_t += (float)(a - b);
        } while (x->flip <= x->flip_t + 1.0f && x->flip >= x->flip_t - 1.0f);
    }
    x->ticks++;
    x->oflip = x->flip;
    x->oopen = x->open;
    int any = x->levels[0] || x->levels[1] || x->levels[2];
    x->open += any ? 0.2f : -0.2f;
    if (x->open < 0.0f) x->open = 0.0f;
    if (x->open > 1.0f) x->open = 1.0f;
    float f = (x->flip_t - x->flip) * 0.4f;
    if (f < -0.2f) f = -0.2f;
    if (f > 0.2f) f = 0.2f;
    x->flip_a += (f - x->flip_a) * 0.9f;
    x->flip += x->flip_a;
}

/* ================================================================== GuiRepair */
#define ANVIL_TEX "textures/gui/container/anvil.png"

/* GuiRepair.drawGuiContainerBackgroundLayer: the window, the field's box (dark without an item), and the cross
 * over the arrow when there are inputs but no output */
void anvil_view_draw_bg(struct ContainerScreen *cs, const ItemStack *left, const ItemStack *right, const ItemStack *out) {
    tex_bind(ANVIL_TEX);
    glColor4f(1, 1, 1, 1);
    gui_draw_tex(cs->left, cs->top, 0, 0, cs->xsize, cs->ysize);
    gui_draw_tex(cs->left + 59, cs->top + 20, 0, cs->ysize + (stack_empty(left) ? 16 : 0), 110, 16);
    if ((!stack_empty(left) || !stack_empty(right)) && stack_empty(out))
        gui_draw_tex(cs->left + 99, cs->top + 45, cs->xsize, 0, 28, 21);
}

/* GuiRepair.drawGuiContainerForegroundLayer */
void anvil_view_draw_fg(struct ContainerScreen *cs, Game *g, int max_cost, const ItemStack *out, int can_take) {
    glDisable(GL_LIGHTING);
    glDisable(GL_BLEND);
    cs_draw_label(i18n("container.repair"), 60, 6);
    if (max_cost <= 0) return;
    uint32_t color = 8453920;
    int show = 1;
    char num[16];
    snprintf(num, sizeof num, "%d", max_cost);
    const char *str = I18N_FMT1("container.repair.cost", num);
    if (max_cost >= 40 && !(g->player && g->player->is_creative)) {
        str = i18n("container.repair.expensive");
        color = 0xFF6060;
    } else if (stack_empty(out)) {
        show = 0;
    } else if (!can_take) {
        color = 0xFF6060;
    }
    if (!show) return;
    uint32_t shade = 0xFF000000u | (color & 0xFCFCFC) >> 2 | (color & 0xFF000000u);
    int x = cs->xsize - 8 - font_width(str);
    if (gui_is_unicode()) {   /* the unicode font gets a dark box instead of the three shadow copies */
        gui_draw_rect(x - 3, 65, cs->xsize - 7, 77, 0xFF000000u);
        gui_draw_rect(x - 2, 66, cs->xsize - 8, 76, 0xFF3B3B3Bu);
    } else {
        font_draw(str, (float)x, 68.0f, shade);
        font_draw(str, (float)(x + 1), 67.0f, shade);
        font_draw(str, (float)(x + 1), 68.0f, shade);
    }
    font_draw(str, (float)x, 67.0f, color);
}

/* GuiTextField.drawTextBox without background (text / disabled colour -1) */
void anvil_view_draw_field(TextField *t) {
    uint32_t color = 0xFFFFFF;
    int len = (int)strlen(t->text);
    if (t->line_scroll > len) t->line_scroll = len;
    char visible[256], before[256];
    font_trim(t->text + t->line_scroll, t->w, visible, sizeof visible);
    int cur = t->cursor - t->line_scroll;
    font_draw_shadow(visible, (float)t->x, (float)t->y, color);
    if (t->focused && t->cursor_counter / 6 % 2 == 0 && cur >= 0 && cur <= (int)strlen(visible)) {
        snprintf(before, sizeof before, "%.*s", cur, visible);
        int cx = t->x + font_width(before);
        if (t->cursor < len || text_u16_units(t->text, len) >= t->max_len) gui_draw_rect(cx, t->y - 1, cx + 1, t->y + 1 + FONT_HEIGHT, 0xFFD0D0D0u);
        else font_draw_shadow("_", (float)cx, (float)t->y, color);
    }
}

/* ================================================================== GuiBeacon */
#define BEACON_TEX "textures/gui/container/beacon.png"

static const int BEACON_EFFECTS[4][2] = {{EFF_SPEED, EFF_HASTE}, {EFF_RESISTANCE, EFF_JUMP_BOOST}, {EFF_STRENGTH, 0}, {EFF_REGENERATION, 0}};
static const int BEACON_EFFECT_COUNT[4] = {2, 2, 1, 1};

static int potion_icon_index(int id) {   /* Potion.getStatusIconIndex */
    switch (id) {
    case EFF_SPEED: return 0;
    case EFF_HASTE: return 2;
    case EFF_STRENGTH: return 4;
    case EFF_REGENERATION: return 7;
    case EFF_JUMP_BOOST: return 10;
    case EFF_RESISTANCE: return 14;
    default: return 0;
    }
}

/* GuiBeacon.Button(id, x, y, iconTexture, iconX, iconY): a GuiButton of 22 by 22 with no label, added to the
 * buttonList ([forgegui3] the screen's buttons kept elsewhere: game.h) */
static BeaconButton *beacon_add_button(BeaconView *b, int kind, int id, int x, int y, int u, int v) {
    BeaconButton *bt = &b->btn[b->nbtn < (int)(sizeof b->btn / sizeof b->btn[0]) ? b->nbtn++ : b->nbtn - 1];
    memset(bt, 0, sizeof *bt);
    button_init(&bt->b, id, b->left + x, b->top + y, 22, 22, "");
    bt->kind = kind; bt->u = u; bt->v = v;
    screen_button_add(&bt->b);
    return bt;
}

static BeaconButton *beacon_add_power(BeaconView *b, int id, int x, int y, int effect, int tier) {
    int icon = potion_icon_index(effect);
    BeaconButton *bt = beacon_add_button(b, BEACON_BTN_POWER, id, x, y, icon % 8 * 18, 198 + icon / 8 * 18);
    bt->effect = effect;
    bt->tier = tier;
    return bt;
}

/* GuiBeacon.updateScreen: the confirm button follows the payment and the primary power; the first time after initGui
 * (buttonsNotDrawn, the levels known) the power buttons are made - ids from 100, each tier's centred over its row -
 * and added to the buttonList */
void beacon_view_tick(BeaconView *b, int has_payment) {
    int primary = beacon_valid_effect(b->primary), id = 100;
    if (!b->built && b->levels >= 0) {
        b->built = 1;
        for (int tier = 0; tier <= 2; tier++) {
            int count = BEACON_EFFECT_COUNT[tier], width = count * 22 + (count - 1) * 2;
            for (int j = 0; j < count; j++) {
                int effect = BEACON_EFFECTS[tier][j];
                BeaconButton *bt = beacon_add_power(b, id++, 76 + j * 24 - width / 2, 22 + tier * 25, effect, tier);
                if (tier >= b->levels) bt->b.enabled = 0;
                else if (effect == primary) bt->selected = 1;
            }
        }
        int count = BEACON_EFFECT_COUNT[3] + 1, width = count * 22 + (count - 1) * 2;
        for (int j = 0; j < count - 1; j++) {
            BeaconButton *bt = beacon_add_power(b, id++, 167 + j * 24 - width / 2, 47, BEACON_EFFECTS[3][j], 3);
            if (3 >= b->levels) bt->b.enabled = 0;
            else if (BEACON_EFFECTS[3][j] == beacon_valid_effect(b->secondary)) bt->selected = 1;
        }
        if (primary) {
            BeaconButton *bt = beacon_add_power(b, id++, 167 + (count - 1) * 24 - width / 2, 47, primary, 3);
            if (3 >= b->levels) bt->b.enabled = 0;
            else if (primary == beacon_valid_effect(b->secondary)) bt->selected = 1;
        }
    }
    if (b->nbtn > 0) b->btn[0].b.enabled = has_payment && primary != 0;   /* beaconConfirmButton.enabled */
}

/* GuiBeacon.initGui: the confirm (-1) and cancel (-2) buttons, the confirm disabled, buttonsNotDrawn */
void beacon_view_init(BeaconView *b, int left, int top) {
    b->nbtn = 0;
    b->built = 0;
    b->left = left;
    b->top = top;
    beacon_add_button(b, BEACON_BTN_CONFIRM, -1, 164, 107, 90, 220)->b.enabled = 0;
    beacon_add_button(b, BEACON_BTN_CANCEL, -2, 190, 107, 112, 220);
}

/* GuiButton.hovered as drawButton sets it (a hidden or removed button is not drawn) */
static int beacon_button_hovered(const BeaconButton *bt, int mx, int my) {
    const Button *b = &bt->b;
    return b->visible && !b->removed && mx >= b->x && my >= b->y && mx < b->x + b->w && my < b->y + b->h;
}

/* drawGuiContainerBackgroundLayer (the window, the four payment items) and the buttons */
void beacon_view_draw_bg(const BeaconView *b, struct ContainerScreen *cs, int mx, int my) {
    tex_bind(BEACON_TEX);
    glColor4f(1, 1, 1, 1);
    gui_draw_tex(cs->left, cs->top, 0, 0, cs->xsize, cs->ysize);
    ItemStack icons[4] = {stack_make(IT_EMERALD, 1, 0), stack_make(IT_DIAMOND, 1, 0), stack_make(IT_GOLD_INGOT, 1, 0), stack_make(IT_IRON_INGOT, 1, 0)};
    for (int i = 0; i < 4; i++) gui_draw_item(&icons[i], cs->left + 42 + 22 * i, cs->top + 109);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_LIGHTING);
    glEnable(GL_TEXTURE_2D);
    for (int i = 0; i < b->nbtn; i++) {   /* GuiScreen.drawScreen: buttons (GuiBeacon.Button.drawButton) */
        const BeaconButton *bt = &b->btn[i];
        int x = bt->b.x, y = bt->b.y, w = bt->b.w;
        if (!bt->b.visible || bt->b.removed) continue;
        tex_bind(BEACON_TEX);
        glColor4f(1, 1, 1, 1);
        int u = 0;
        if (!bt->b.enabled) u += w * 2;
        else if (bt->selected) u += w;
        else if (beacon_button_hovered(bt, mx, my)) u += w * 3;
        gui_draw_tex(x, y, u, 219, w, bt->b.h);
        if (bt->kind == BEACON_BTN_POWER) tex_bind("textures/gui/container/inventory.png");
        gui_draw_tex(x + 2, y + 2, bt->u, bt->v, 18, 18);
    }
}

/* drawGuiContainerForegroundLayer: the two headings and the hovered button's tooltip */
void beacon_view_draw_fg(const BeaconView *b, struct ContainerScreen *cs, Game *g, int mx, int my) {
    font_draw_centered(i18n("tile.beacon.primary"), 62, 10, 0xE0E0E0);
    font_draw_centered(i18n("tile.beacon.secondary"), 169, 10, 0xE0E0E0);
    for (int i = 0; i < b->nbtn; i++) {
        const BeaconButton *bt = &b->btn[i];
        if (!beacon_button_hovered(bt, mx, my)) continue;
        char text[128];
        if (bt->kind == BEACON_BTN_CONFIRM) snprintf(text, sizeof text, "%s", i18n("gui.done"));
        else if (bt->kind == BEACON_BTN_CANCEL) snprintf(text, sizeof text, "%s", i18n("gui.cancel"));
        else snprintf(text, sizeof text, "%s%s", i18n(potion_name(bt->effect)), bt->tier >= 3 && bt->effect != EFF_REGENERATION ? " II" : "");
        const char *line = text;
        gui_draw_tooltip(g, &line, 1, mx - cs->left, my - cs->top);
        break;
    }
}

/* GuiBeacon.actionPerformed: by the id for confirm and cancel (a mod's button of id -1 or -2 too), a PowerButton's
 * choice otherwise */
static int beacon_view_action(BeaconView *b, const Button *act, int has_payment) {
    if (!act) return -1;
    if (act->id == -2) return BEACON_BTN_CANCEL;
    if (act->id == -1) return BEACON_BTN_CONFIRM;
    for (int i = 0; i < b->nbtn; i++) {
        const BeaconButton *bt = &b->btn[i];
        if (&bt->b != act || bt->kind != BEACON_BTN_POWER) continue;
        if (bt->selected) return -1;
        if (bt->tier < 3) b->primary = bt->effect;   /* tileBeacon.setField(1 / 2, Potion.getIdFromPotion(effect)) */
        else b->secondary = bt->effect;
        screen_buttons_clear();                      /* this.buttonList.clear(): the mods' buttons with them */
        beacon_view_init(b, b->left, b->top);        /* this.initGui() */
        beacon_view_tick(b, has_payment);            /* this.updateScreen() */
        return BEACON_BTN_POWER;
    }
    return -1;
}

/* [forgegui4] the beacon a press is on, for its actionPerformed (game.c ScreenAction) */
static BeaconView *beacon_pressing;
static int beacon_pressing_payment, beacon_last;
static void (*beacon_on_acted)(Screen *s, Game *g, int what);

static void beacon_view_act(Screen *s, Game *g, Button *act) {
    int r = beacon_view_action(beacon_pressing, act, beacon_pressing_payment);
    if (r == -1) return;
    beacon_last = r;
    if (beacon_on_acted) beacon_on_acted(s, g, r);
}

/* GuiScreen.mouseClicked: [forgegui4] every button the press is on, in buttonList's order - ActionPerformedEvent.Pre
 * (game.c screen_button_act; cancelled, the loop ends), the click, actionPerformed with the button it left (a power
 * chosen makes the buttons again: the loop goes on over the new ones, as Forge's index over buttonList does), Post -
 * then [forgegui3] the mods' after them */
int beacon_view_click(BeaconView *b, int mx, int my, int has_payment, void (*acted)(Screen *s, Game *g, int what)) {
    unsigned shown = screen_shown();
    beacon_pressing = b;
    beacon_pressing_payment = has_payment;
    beacon_on_acted = acted;
    beacon_last = -1;
    for (int i = 0; i < b->nbtn; i++) {
        Button *bt = &b->btn[i].b, *act;
        if (!button_hit(bt, mx, my)) continue;
        int go = screen_button_act(bt, &act);
        if (screen_shown() != shown) return beacon_last;
        if (!go) return beacon_last;
        gui_play_click();
        if (!screen_button_done(beacon_view_act, act)) return beacon_last;
    }
    screen_mods_press(mx, my, beacon_view_act);
    return beacon_last;
}
