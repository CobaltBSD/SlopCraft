/* gui_book.c - GuiScreenBook (writable book editing / signing, written book reading) and the book item NBT logic
 * of ItemWritableBook / ItemWrittenBook / NetHandlerPlayServer (MC|BEdit, MC|BSign). See maps.h. */
#include "maps.h"
#include "gui_screens.h"
#include "net.h"
#include "textures.h"
#include <stdlib.h>
#include <string.h>

#define BOOK_TEX "textures/gui/book.png"
#define SECT "\xC2\xA7"

/* ================================================================== NBT logic */
static Nbt *tag_or_create(ItemStack *st) {
    if (!st->tag) st->tag = nbt_new(TAG_COMPOUND, "tag");
    return st->tag;
}

static Nbt *string_list(const char *name, const char *const *items, int count) {
    Nbt *l = nbt_new(TAG_LIST, name);
    l->list_type = TAG_STRING;
    for (int i = 0; i < count; i++) {
        Nbt *s = nbt_new(TAG_STRING, NULL);
        free(s->str);
        s->str = xstrdup(items[i] ? items[i] : "");
        nbt_add(l, s);
    }
    return l;
}

/* NBTTagCompound.getTagList(name, 8): the list only if it is a list of strings (or empty) */
static Nbt *pages_list(const Nbt *tag) {
    Nbt *l = tag ? nbt_get(tag, "pages") : NULL;
    if (!l || l->type != TAG_LIST) return NULL;
    if (l->count > 0 && l->list_type != TAG_STRING) return NULL;
    return l;
}

static int utf16_length(const char *s) {
    int n = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if ((*p & 0xC0) == 0x80) continue;
        n += *p >= 0xF0 ? 2 : 1;
    }
    return n;
}

int book_writable_valid(const Nbt *tag) {
    if (!tag) return 0;
    Nbt *l = nbt_get(tag, "pages");
    if (!l || l->type != TAG_LIST) return 0;
    Nbt *pl = pages_list(tag);
    for (int i = 0; pl && i < pl->count; i++)
        if (utf16_length(pl->children[i]->str ? pl->children[i]->str : "") > 32767) return 0;
    return 1;
}

int book_written_valid(const Nbt *tag) {
    if (!book_writable_valid(tag)) return 0;
    Nbt *t = nbt_get(tag, "title");
    if (!t || t->type != TAG_STRING || utf16_length(t->str) > 32) return 0;
    Nbt *a = nbt_get(tag, "author");
    return a && a->type == TAG_STRING;
}

/* Gson with HTML escaping (the Minecraft text component GSON uses the default GsonBuilder) */
void book_json_text(const char *text, char *out, size_t n) {
    size_t k = 0;
    const char *head = "{\"text\":\"";
    for (const char *p = head; *p && k + 1 < n; p++) out[k++] = *p;
    for (const unsigned char *p = (const unsigned char *)text; *p && k + 8 < n; p++) {
        unsigned char c = *p;
        const char *esc = NULL;
        char buf[8];
        switch (c) {
        case '"': esc = "\\\""; break;
        case '\\': esc = "\\\\"; break;
        case '\t': esc = "\\t"; break;
        case '\b': esc = "\\b"; break;
        case '\n': esc = "\\n"; break;
        case '\r': esc = "\\r"; break;
        case '\f': esc = "\\f"; break;
        case '<': case '>': case '&': case '=': case '\'':
            snprintf(buf, sizeof buf, "\\u%04x", c); esc = buf; break;
        default:
            if (c < 0x20) { snprintf(buf, sizeof buf, "\\u%04x", c); esc = buf; }
            else if (c == 0xE2 && p[1] == 0x80 && (p[2] == 0xA8 || p[2] == 0xA9)) {
                snprintf(buf, sizeof buf, "\\u%04x", p[2] == 0xA8 ? 0x2028 : 0x2029); esc = buf; p += 2;
            }
            break;
        }
        if (esc) { for (; *esc && k + 1 < n; esc++) out[k++] = *esc; }
        else out[k++] = (char)c;
    }
    if (k + 2 < n) { out[k++] = '"'; out[k++] = '}'; }
    out[k < n ? k : n - 1] = 0;
}

static char *json_text_alloc(const char *text) {
    size_t n = strlen(text) * 6 + 16;
    char *s = xmalloc(n);
    book_json_text(text, s, n);
    return s;
}

void book_apply_edit(ItemStack *held, const char *const *pages, int count) {
    if (stack_empty(held) || held->id != ITEM_WRITABLE_BOOK) return;
    nbt_add(tag_or_create(held), string_list("pages", pages, count));
}

int book_apply_sign(ItemStack *held, const char *const *pages, int count, const char *title, const char *author) {
    if (stack_empty(held) || held->id != ITEM_WRITABLE_BOOK) return 0;
    if (utf16_length(title) > 32) return 0;   /* validBookTagContents on the sent stack */
    ItemStack book = stack_make(ITEM_WRITTEN_BOOK, 1, 0);
    Nbt *t = tag_or_create(&book);
    nbt_set_string(t, "author", author);
    nbt_set_string(t, "title", title);
    char **json = xcalloc((size_t)(count > 0 ? count : 1), sizeof *json);
    for (int i = 0; i < count; i++) json[i] = json_text_alloc(pages[i] ? pages[i] : "");
    nbt_add(t, string_list("pages", (const char *const *)json, count));
    for (int i = 0; i < count; i++) free(json[i]);
    free(json);
    stack_free(held);
    *held = book;
    return 1;
}

char *commands_book_page(Entity *player, const char *page);   /* commands.c: one page through processComponent */

/* ItemWrittenBook.resolveContents: once ("resolved"), every page of a valid book goes through fromJsonLenient,
 * processComponent with the player as sender and target, and componentToJson; a page that fails either is a
 * TextComponentString of its raw text */
int book_resolve(ItemStack *st, Entity *player) {
    if (stack_empty(st) || !st->tag) return 0;
    if (nbt_int(st->tag, "resolved", 0)) return 0;
    nbt_set_int(st->tag, TAG_BYTE, "resolved", 1);
    if (!book_written_valid(st->tag)) return 0;
    Nbt *l = pages_list(st->tag);
    for (int i = 0; l && i < l->count; i++) {
        Nbt *pg = l->children[i];
        char *repl = commands_book_page(player, pg->str ? pg->str : "");
        free(pg->str);
        pg->str = repl;
    }
    return 1;
}

/* ================================================================== FontRenderer.listFormattedStringToWidth */
static uint32_t cp_at(const char *s, int len, int i, int *next) {
    const unsigned char *p = (const unsigned char *)s + i;
    uint32_t c = p[0];
    int n = 1;
    if (c >= 0xF0 && i + 3 < len + 1) { c = (c & 7) << 18 | (p[1] & 63) << 12 | (p[2] & 63) << 6 | (p[3] & 63); n = 4; }
    else if (c >= 0xE0) { c = (c & 15) << 12 | (p[1] & 63) << 6 | (p[2] & 63); n = 3; }
    else if (c >= 0xC0) { c = (c & 31) << 6 | (p[1] & 63); n = 2; }
    if (i + n > len) n = len - i;
    *next = i + n;
    return c;
}

static int is_format_color(uint32_t c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
static int is_format_special(uint32_t c) { return (c >= 'k' && c <= 'o') || (c >= 'K' && c <= 'O') || c == 'r' || c == 'R'; }

/* sizeStringToWidth: byte index of the wrap point */
static int size_to_width(const char *s, int len, int wrap) {
    int j = 0, l = -1, bold = 0, k = 0;
    while (k < len) {
        int nx;
        uint32_t c = cp_at(s, len, k, &nx);
        if (c == '\n') { l = k; break; }
        if (c == 0xA7) {
            if (nx < len) {
                uint32_t c1 = cp_at(s, len, nx, &nx);
                if (c1 == 'l' || c1 == 'L') bold = 1;
                else if (c1 == 'r' || c1 == 'R' || is_format_color(c1)) bold = 0;
            }
        } else {
            if (c == ' ') l = k;
            j += font_char_width(c);
            if (bold) j++;
        }
        if (j > wrap) break;
        k = nx;
    }
    return k != len && l != -1 && l < k ? l : k;
}

/* getFormatFromString */
static void format_from(const char *s, int len, char *out, size_t n) {
    out[0] = 0;
    for (int i = 0; i < len;) {
        int nx;
        uint32_t c = cp_at(s, len, i, &nx);
        if (c == 0xA7 && nx < len) {
            int nx2;
            uint32_t c1 = cp_at(s, len, nx, &nx2);
            if (is_format_color(c1)) snprintf(out, n, SECT "%c", (char)c1);
            else if (is_format_special(c1)) { size_t l = strlen(out); snprintf(out + l, n - l, SECT "%c", (char)c1); }
        }
        i = nx;
    }
}

typedef struct { char **lines; int count; } Lines;

static void lines_free(Lines *l) {
    for (int i = 0; i < l->count; i++) free(l->lines[i]);
    free(l->lines);
    l->lines = NULL;
    l->count = 0;
}

static void lines_push(Lines *l, const char *s, int len) {
    l->lines = xrealloc(l->lines, sizeof(char *) * (size_t)(l->count + 1));
    char *c = xmalloc((size_t)len + 1);
    memcpy(c, s, (size_t)len);
    c[len] = 0;
    l->lines[l->count++] = c;
}

/* wrapFormattedStringToWidth(str).split("\n") (trailing empty strings removed like String.split) */
static Lines wrap_lines(const char *str, int wrap) {
    Lines out = {0};
    Buf joined = {0};
    char *cur = xstrdup(str);
    for (int guard = 0; guard < 10000; guard++) {
        int len = (int)strlen(cur);
        int i = size_to_width(cur, len, wrap);
        if (len <= i) { buf_push(&joined, cur, (size_t)len); break; }
        int skip = cur[i] == ' ' || cur[i] == '\n';
        if (i == 0 && !skip) { int nx; cp_at(cur, len, 0, &nx); i = nx; skip = 0; }
        buf_push(&joined, cur, (size_t)i);
        buf_push(&joined, "\n", 1);
        char fmt[128];
        format_from(cur, i, fmt, sizeof fmt);
        size_t rest = strlen(cur + i + skip);
        char *next = xmalloc(strlen(fmt) + rest + 1);
        memcpy(next, fmt, strlen(fmt));
        memcpy(next + strlen(fmt), cur + i + skip, rest + 1);
        free(cur);
        cur = next;
    }
    free(cur);
    buf_push(&joined, "", 1);
    const char *s = (const char *)joined.data;
    const char *start = s;
    for (const char *p = s;; p++) {
        if (*p == '\n' || *p == 0) {
            lines_push(&out, start, (int)(p - start));
            if (!*p) break;
            start = p + 1;
        }
    }
    while (out.count > 1 && out.lines[out.count - 1][0] == 0) { free(out.lines[--out.count]); }
    buf_free(&joined);
    return out;
}

static int word_wrapped_height(const char *s, int wrap) {
    Lines l = wrap_lines(s, wrap);
    int h = FONT_HEIGHT * l.count;
    lines_free(&l);
    return h;
}

/* FontRenderer.drawSplitString */
static void draw_split_string(const char *s, int x, int y, int wrap, uint32_t color) {
    char *t = xstrdup(s);
    size_t n = strlen(t);
    while (n > 0 && t[n - 1] == '\n') t[--n] = 0;
    Lines l = wrap_lines(t, wrap);
    for (int i = 0; i < l.count; i++) { font_draw(l.lines[i], (float)x, (float)y, color); y += FONT_HEIGHT; }
    lines_free(&l);
    free(t);
}

/* ================================================================== GuiScreenBook */
typedef struct {
    ButtonList buttons;           /* 0 done, 3 sign, 5 finalize, 4 cancel */
    Button next_page, prev_page;  /* NextPageButton ids 1, 2 */
    int hand, slot;
    int is_unsigned, modified, signing, update_count;
    int total_pages, curr_page;
    char **pages; int page_count; int has_pages;   /* bookPages (NULL list when !has_pages) */
    char title[128];
    int cached_page;
    Lines cached; int cached_valid;
} BookData;

static ItemStack *book_stack(Player *p, BookData *d) {
    if (!p) return NULL;
    return d->hand ? &p->offhand : &p->main[d->slot];
}

static void pages_add(BookData *d, const char *s) {
    d->pages = xrealloc(d->pages, sizeof(char *) * (size_t)(d->page_count + 1));
    d->pages[d->page_count++] = xstrdup(s);
}

static const char *page_get(BookData *d) {
    if (d->has_pages && d->curr_page >= 0 && d->curr_page < d->page_count) return d->pages[d->curr_page];
    return "";
}

static void page_set(BookData *d, const char *s) {
    if (d->has_pages && d->curr_page >= 0 && d->curr_page < d->page_count) {
        char *c = xstrdup(s);
        free(d->pages[d->curr_page]);
        d->pages[d->curr_page] = c;
        d->modified = 1;
    }
}

static void page_insert(BookData *d, const char *s) {
    const char *cur = page_get(d);
    size_t n = strlen(cur) + strlen(s) + 1;
    char *joined = xmalloc(n);
    snprintf(joined, n, "%s%s", cur, s);
    char *probe = xmalloc(n + 8);
    snprintf(probe, n + 8, "%s" SECT "0_", joined);
    if (word_wrapped_height(probe, 118) <= 128 && utf16_length(joined) < 256) page_set(d, joined);
    free(probe);
    free(joined);
}

static void update_buttons(BookData *d) {
    d->next_page.visible = !d->signing && (d->curr_page < d->total_pages - 1 || d->is_unsigned);
    d->prev_page.visible = !d->signing && d->curr_page > 0;
    Button *done = bl_find(&d->buttons, 0);
    if (done) done->visible = !d->is_unsigned || !d->signing;
    if (d->is_unsigned) {
        Button *sign = bl_find(&d->buttons, 3), *cancel = bl_find(&d->buttons, 4), *fin = bl_find(&d->buttons, 5);
        if (sign) sign->visible = !d->signing;
        if (cancel) cancel->visible = d->signing;
        if (fin) {
            fin->visible = d->signing;
            const char *t = d->title;
            while (*t == ' ') t++;
            fin->enabled = *t != 0;
        }
    }
}

static void trimmed_title(const char *in, char *out, size_t n) {
    while (*in && (unsigned char)*in <= ' ') in++;
    snprintf(out, n, "%s", in);
    size_t l = strlen(out);
    while (l > 0 && (unsigned char)out[l - 1] <= ' ') out[--l] = 0;
}

/* sendBookToServer */
static void send_book(BookData *d, Game *g, int sign) {
    if (!d->is_unsigned || !d->modified || !d->has_pages) return;
    while (d->page_count > 1 && d->pages[d->page_count - 1][0] == 0) free(d->pages[--d->page_count]);
    ItemStack *st = book_stack(g->player, d);
    if (stack_empty(st) || st->id != ITEM_WRITABLE_BOOK) return;
    char title[128];
    trimmed_title(d->title, title, sizeof title);
    if (net_active()) {
        /* GuiScreenBook.sendBookToServer: the pages go into the held writable_book (and, to sign, the author and
         * the title), which goes out as it is in one MC|BEdit / MC|BSign payload. The server makes the written
         * book (pages as text components) and sends the slot back; a server is entitled to refuse a sign payload
         * whose stack is anything but a writable_book. */
        book_apply_edit(st, (const char *const *)d->pages, d->page_count);
        if (sign) {
            Nbt *t = st->tag;
            if (t) { nbt_set_string(t, "author", g_net.username); nbt_set_string(t, "title", title); }
            net_send_book_sign(st);
        } else {
            net_send_book_edit(st);
        }
        return;
    }
    if (sign) book_apply_sign(st, (const char *const *)d->pages, d->page_count, title, entity_player_name(&g->player->e));
    else book_apply_edit(st, (const char *const *)d->pages, d->page_count);
}

static void add_new_page(BookData *d) {
    if (!d->has_pages || d->page_count >= 50) return;
    pages_add(d, "");
    d->total_pages++;
    d->modified = 1;
}

static void book_init(Screen *s, Game *g) {
    (void)g;
    BookData *d = s->data;
    bl_clear(&d->buttons);
    int w = s->width;
    if (d->is_unsigned) {
        bl_add(&d->buttons, 3, w / 2 - 100, 196, 98, 20, i18n("book.signButton"));
        bl_add(&d->buttons, 0, w / 2 + 2, 196, 98, 20, i18n("gui.done"));
        bl_add(&d->buttons, 5, w / 2 - 100, 196, 98, 20, i18n("book.finalizeButton"));
        bl_add(&d->buttons, 4, w / 2 + 2, 196, 98, 20, i18n("gui.cancel"));
    } else {
        bl_add(&d->buttons, 0, w / 2 - 100, 196, 200, 20, i18n("gui.done"));
    }
    int n = (w - 192) / 2;
    button_init(&d->next_page, 1, n + 120, 156, 23, 13, "");
    button_init(&d->prev_page, 2, n + 38, 156, 23, 13, "");
    update_buttons(d);
}

static void book_tick(Screen *s, Game *g) {
    (void)g;
    ((BookData *)s->data)->update_count++;
}

static void draw_page_button(const Button *b, int forward, int mx, int my) {
    if (!b->visible) return;
    int hover = mx >= b->x && my >= b->y && mx < b->x + b->w && my < b->y + b->h;
    glColor4f(1, 1, 1, 1);
    tex_bind(BOOK_TEX);
    gui_draw_tex(b->x, b->y, hover ? 23 : 0, forward ? 192 : 205, 23, 13);
}

static void book_draw(Screen *s, Game *g, int mx, int my, float partial) {
    (void)partial;
    BookData *d = s->data;
    glColor4f(1, 1, 1, 1);
    glEnable(GL_ALPHA_TEST);
    tex_bind(BOOK_TEX);
    int n3 = (s->width - 192) / 2;
    gui_draw_tex(n3, 2, 0, 0, 192, 192);
    if (d->signing) {
        char str[160];
        if (d->is_unsigned) snprintf(str, sizeof str, "%s%s", d->title, d->update_count / 6 % 2 == 0 ? SECT "0_" : SECT "7_");
        else snprintf(str, sizeof str, "%s", d->title);
        const char *edit = i18n("book.editTitle");
        font_draw(edit, (float)(n3 + 36 + (116 - font_width(edit)) / 2), 34.0f, 0);
        font_draw(str, (float)(n3 + 36 + (116 - font_width(str)) / 2), 50.0f, 0);
        const char *by = i18n_fmt("book.byAuthor", g_game.player ? entity_player_name(&g_game.player->e) : "");   /* editingPlayer.getName() */
        char by2[300];
        snprintf(by2, sizeof by2, SECT "8%s", by);
        font_draw(by2, (float)(n3 + 36 + (116 - font_width(by)) / 2), 60.0f, 0);
        draw_split_string(i18n("book.finalizeWarning"), n3 + 36, 82, 116, 0);
    } else {
        char a[16], b[16];
        snprintf(a, sizeof a, "%d", d->curr_page + 1);
        snprintf(b, sizeof b, "%d", d->total_pages);
        const char *ind = i18n_fmt("book.pageIndicator", a, b);
        const char *page = d->has_pages && d->curr_page >= 0 && d->curr_page < d->page_count ? d->pages[d->curr_page] : "";
        char *text = NULL;
        if (d->is_unsigned) {
            size_t n = strlen(page) + 8;
            text = xmalloc(n);
            /* a right-to-left font gets a plain "_" (its colour codes would be reordered with the text) */
            snprintf(text, n, "%s%s", page, font_get_bidi() ? "_" : d->update_count / 6 % 2 == 0 ? SECT "0_" : SECT "7_");
        } else if (d->cached_page != d->curr_page) {
            lines_free(&d->cached);
            d->cached_valid = 0;
            ItemStack *st = book_stack(g->player, d);
            if (st && book_written_valid(st->tag)) {
                const char *p = page;
                while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
                JVal *v = (*p == '{' || *p == '[' || *p == '"') ? json_parse(page) : NULL;
                if (v) {
                    json_free(v);
                    char *formatted = net_text_format_json(page);
                    d->cached = wrap_lines(formatted, 116);
                    free(formatted);
                    d->cached_valid = 1;
                }
            } else {
                lines_push(&d->cached, SECT "4* Invalid book tag *", (int)strlen(SECT "4* Invalid book tag *"));
                d->cached_valid = 1;
            }
            d->cached_page = d->curr_page;
        }
        font_draw(ind, (float)(n3 - font_width(ind) + 192 - 44), 18.0f, 0);
        if (d->is_unsigned || !d->cached_valid) {
            draw_split_string(text ? text : page, n3 + 36, 34, 116, 0);
        } else {
            int count = 128 / FONT_HEIGHT < d->cached.count ? 128 / FONT_HEIGHT : d->cached.count;
            for (int i = 0; i < count; i++) font_draw(d->cached.lines[i], (float)(n3 + 36), (float)(34 + i * FONT_HEIGHT), 0);
        }
        free(text);
    }
    glColor4f(1, 1, 1, 1);
    bl_draw(&d->buttons, mx, my);
    draw_page_button(&d->next_page, 1, mx, my);
    draw_page_button(&d->prev_page, 0, mx, my);
}

static void action(Screen *s, Game *g, int id) {
    BookData *d = s->data;
    if (id == 0) {
        send_book(d, g, 0);           /* vanilla closes first; the screen data must still exist here */
        game_display_screen(g, NULL);
        return;
    } else if (id == 3 && d->is_unsigned) {
        d->signing = 1;
    } else if (id == 1) {
        if (d->curr_page < d->total_pages - 1) d->curr_page++;
        else if (d->is_unsigned) {
            add_new_page(d);
            if (d->curr_page < d->total_pages - 1) d->curr_page++;
        }
    } else if (id == 2) {
        if (d->curr_page > 0) d->curr_page--;
    } else if (id == 5 && d->signing) {
        send_book(d, g, 1);
        game_display_screen(g, NULL);
        return;
    } else if (id == 4 && d->signing) {
        d->signing = 0;
    }
    update_buttons(d);
}

static void book_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    BookData *d = s->data;
    if (button != 0) return;
    Button *b = bl_press(&d->buttons, x, y, button);
    if (b) {
        if (b->enabled) action(s, g, b->id);
        return;
    }
    if (button_hit(&d->next_page, x, y)) { gui_play_click(); action(s, g, 1); }
    else if (button_hit(&d->prev_page, x, y)) { gui_play_click(); action(s, g, 2); }
}

static int allowed_char(uint32_t c) { return c != 0xA7 && c >= ' ' && c != 127; }

static void utf8_encode(uint32_t c, char *out) {
    memset(out, 0, 5);
    if (c < 0x80) out[0] = (char)c;
    else if (c < 0x800) { out[0] = (char)(0xC0 | c >> 6); out[1] = (char)(0x80 | (c & 63)); }
    else if (c < 0x10000) { out[0] = (char)(0xE0 | c >> 12); out[1] = (char)(0x80 | (c >> 6 & 63)); out[2] = (char)(0x80 | (c & 63)); }
    else { out[0] = (char)(0xF0 | c >> 18); out[1] = (char)(0x80 | (c >> 12 & 63)); out[2] = (char)(0x80 | (c >> 6 & 63)); out[3] = (char)(0x80 | (c & 63)); }
}

static void remove_last_char(char *s) {
    size_t len = strlen(s);
    if (!len) return;
    size_t k = len - 1;
    while (k > 0 && ((unsigned char)s[k] & 0xC0) == 0x80) k--;
    s[k] = 0;
}

static void book_key(Screen *s, Game *g, int key, uint32_t chr) {
    BookData *d = s->data;
    if (key == KEY_ESCAPE) { game_display_screen(g, NULL); return; }   /* GuiScreen.keyTyped */
    if (!d->is_unsigned) return;
    if (d->signing) {   /* keyTypedInTitle */
        if (key == KEY_BACK) {
            if (d->title[0]) { remove_last_char(d->title); update_buttons(d); }
            return;
        }
        if (key == KEY_RETURN || key == 156) {
            if (d->title[0]) { send_book(d, g, 1); game_display_screen(g, NULL); }
            return;
        }
        if (!key && utf16_length(d->title) < 16 && allowed_char(chr)) {
            char enc[5];
            utf8_encode(chr, enc);
            size_t l = strlen(d->title);
            if (l + strlen(enc) < sizeof d->title) memcpy(d->title + l, enc, strlen(enc) + 1);
            update_buttons(d);
            d->modified = 1;
        }
        return;
    }
    /* keyTypedInBook */
    if (key == KEY_V && (plat_key_down(KEY_LCONTROL) || plat_key_down(KEY_RCONTROL)) &&
        !plat_key_down(KEY_LSHIFT) && !plat_key_down(KEY_RSHIFT) && !plat_key_down(KEY_LMENU) && !plat_key_down(KEY_RMENU)) {
        const char *clip = plat_clipboard_get();
        if (clip) page_insert(d, clip);
        return;
    }
    if (key == KEY_BACK) {
        const char *cur = page_get(d);
        if (cur[0]) {
            char *c = xstrdup(cur);
            remove_last_char(c);
            page_set(d, c);
            free(c);
        }
        return;
    }
    if (key == KEY_RETURN || key == 156) { page_insert(d, "\n"); return; }
    if (!key && allowed_char(chr)) {
        char enc[5];
        utf8_encode(chr, enc);
        page_insert(d, enc);
    }
}

static void book_close(Screen *s, Game *g) {
    (void)g;
    BookData *d = s->data;
    if (!d) return;
    for (int i = 0; i < d->page_count; i++) free(d->pages[i]);
    free(d->pages);
    lines_free(&d->cached);
    free(d);
    s->data = NULL;
}

static const ScreenClass BOOK_CLASS = {"GuiScreenBook", book_init, book_draw, book_tick, book_key, book_mouse_down, NULL, NULL, NULL, book_close, 1};

Screen *screen_book(Player *p, int hand, int is_unsigned) {
    BookData *d = xcalloc(1, sizeof *d);
    d->hand = hand;
    d->slot = p ? p->current_item : 0;
    d->is_unsigned = is_unsigned;
    d->total_pages = 1;
    d->cached_page = -1;
    ItemStack *st = book_stack(p, d);
    if (st && st->tag) {
        Nbt *l = pages_list(st->tag);
        d->has_pages = 1;   /* getTagList never returns null */
        for (int i = 0; l && i < l->count; i++) pages_add(d, l->children[i]->str ? l->children[i]->str : "");
        d->total_pages = d->page_count < 1 ? 1 : d->page_count;
    }
    if (!d->has_pages && is_unsigned) {
        d->has_pages = 1;
        pages_add(d, "");
        d->total_pages = 1;
    }
    return screen_new(&BOOK_CLASS, d);
}

void book_open(Player *p, int hand, int is_unsigned) {
    game_display_screen(&g_game, screen_book(p, hand, is_unsigned));
}
