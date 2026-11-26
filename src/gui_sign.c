/* gui_sign.c - GuiEditSign: edits the four lines of a sign tile entity ("Text1".."Text4" JSON text components).
 * Vanilla draws the sign with TileEntitySignRenderer under an orthographic, straight-on view, where only the
 * board's front face (and a standing sign's stick under it) can be seen; that face is drawn here directly, at the
 * place and scale the renderer's transforms give it on this screen, which is the same picture. A line keeps its
 * styles until a key is pressed on it, which makes it a plain TextComponentString of its unformatted text, as
 * GuiEditSign.keyTyped does; the server then sets all four lines to plain text (NetHandlerPlayServer
 * .processUpdateSign). */
#include "gui_screens.h"
#include "net.h"
#include "textures.h"
#include "blocks_internal.h"
#include "tile_tick.h"
#include <stdlib.h>
#include <string.h>


typedef struct {
    ButtonList buttons;
    int x, y, z;
    char lines[4][384];        /* getUnformattedText of each line */
    char formatted[4][512];    /* getFormattedText while the line is still the sign's own component */
    int plain[4];              /* the line has been replaced by a TextComponentString */
    int edit_line, update_counter;
} SignData;

/* flattens a JSON text component (text + extra[]) into plain text */
static void component_text(const JVal *v, char *out, size_t n) {
    if (!v) return;
    if (v->type == J_STR) { size_t l = strlen(out); snprintf(out + l, n - l, "%s", v->str); return; }
    if (v->type == J_ARR) { for (int i = 0; i < v->count; i++) component_text(v->items[i], out, n); return; }
    if (v->type != J_OBJ) return;
    const char *t = json_str(v, "text", NULL);
    if (t) { size_t l = strlen(out); snprintf(out + l, n - l, "%s", t); }
    else if (json_str(v, "translate", NULL)) { size_t l = strlen(out); snprintf(out + l, n - l, "%s", i18n(json_str(v, "translate", ""))); }
    component_text(json_get(v, "extra"), out, n);
}

static void json_escape(const char *s, char *out, size_t n) {
    size_t k = 0;
    for (; *s && k + 7 < n; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') { out[k++] = '\\'; out[k++] = (char)c; }
        else if (c < 0x20) k += (size_t)snprintf(out + k, n - k, "\\u%04x", c);
        else out[k++] = (char)c;
    }
    out[k] = 0;
}

static void sign_load(SignData *d, Game *g) {
    Nbt *t = g->world ? tile_get_or_create(g->world, d->x, d->y, d->z) : NULL;
    for (int i = 0; i < 4; i++) {
        char key[8];
        snprintf(key, sizeof key, "Text%d", i + 1);
        d->lines[i][0] = 0;
        const char *raw = t ? nbt_string(t, key, NULL) : NULL;
        if (!raw || !raw[0]) continue;
        JVal *v = json_parse(raw);
        if (v) { component_text(v, d->lines[i], sizeof d->lines[i]); json_free(v); }
        else snprintf(d->lines[i], sizeof d->lines[i], "%s", raw);
        char *f = net_text_format_json(raw);
        snprintf(d->formatted[i], sizeof d->formatted[i], "%s", f);
        free(f);
    }
}

static void sign_save(SignData *d, Game *g) {
    if (!g->world) return;
    if (net_active()) {
        const char *const lines[4] = {d->lines[0], d->lines[1], d->lines[2], d->lines[3]};
        net_send_update_sign(d->x, d->y, d->z, lines);
    }
    int id = BS_ID(world_get_state(g->world, d->x, d->y, d->z));
    if (id != ID_STANDING_SIGN && id != ID_WALL_SIGN) return;
    Nbt *t = tile_get_or_create(g->world, d->x, d->y, d->z);
    if (!t) return;
    for (int i = 0; i < 4; i++) {
        char key[8], esc[1200], json[1300];
        snprintf(key, sizeof key, "Text%d", i + 1);
        json_escape(d->lines[i], esc, sizeof esc);
        snprintf(json, sizeof json, "{\"text\":\"%s\"}", esc);
        nbt_set_string(t, key, json);
    }
    Chunk *c = world_get_chunk_if_loaded(g->world, d->x >> 4, d->z >> 4);
    if (c) c->is_modified = 1;
    world_mark_render_dirty(g->world, d->x, d->y, d->z, d->x, d->y, d->z);
}

static void sign_init(Screen *s, Game *g) {
    (void)g;
    SignData *d = s->data;
    bl_clear(&d->buttons);
    bl_add(&d->buttons, 0, s->width / 2 - 100, s->height / 4 + 120, 200, 20, i18n("gui.done"));
}

static void sign_tick(Screen *s, Game *g) {
    (void)g;
    ((SignData *)s->data)->update_counter++;
}

static void sign_draw(Screen *s, Game *g, int mx, int my, float partial) {
    (void)partial;
    SignData *d = s->data;
    gui_draw_default_background(g);
    font_draw_centered(i18n("sign.edit"), s->width / 2, 40, 0xFFFFFF);
    int standing = g->world && BS_ID(world_get_state(g->world, d->x, d->y, d->z)) == ID_STANDING_SIGN;
    const float S = 93.75f;
    /* anchor (TileEntitySignRenderer origin) is 1.3125 blocks below the screen top at standard scale */
    float anchor = 1.3125f * S;
    if (!standing) anchor = (1.0625f - 0.5f + 0.75f + 0.3125f) * S;   /* wall sign: extra translate(0,-0.3125,-0.4375) */
    float cx = (float)(s->width / 2);
    tex_bind("textures/entity/sign.png");
    glColor4f(1, 1, 1, 1);
    /* board: box y -14..-2, x -12..12 (model units) scaled by 2/3 */
    float k = S * 0.6666667f / 16.0f;
    int bx0 = (int)(cx - 12.0f * k), bx1 = (int)(cx + 12.0f * k);
    int by0 = (int)(anchor - 14.0f * k), by1 = (int)(anchor - 2.0f * k);
    gui_draw_tex_scaled(bx0, by0, 2.0f, 2.0f, bx1 - bx0, by1 - by0, 24, 12, 64.0f, 32.0f);
    if (standing) {
        int sx0 = (int)(cx - 1.0f * k), sx1 = (int)(cx + 1.0f * k);
        int sy0 = (int)(anchor - 2.0f * k), sy1 = (int)(anchor + 12.0f * k);
        gui_draw_tex_scaled(sx0, sy0, 2.0f, 16.0f, sx1 - sx0, sy1 - sy0, 2, 14, 64.0f, 32.0f);
    }
    /* text: translate(0, 1/3) then scale 1/96 */
    float ty = anchor - 0.33333334f * S;
    float fs = 0.010416667f * S;
    glPushMatrix();
    glTranslatef(cx, ty, 0.0f);
    glScalef(fs, fs, 1.0f);
    int editing = d->update_counter / 6 % 2 == 0 ? d->edit_line : -1;
    for (int i = 0; i < 4; i++) {
        /* TileEntitySignRenderer: the first line of splitText(signText[i], 90, font, false, true), formatted */
        char line[1100], first[1024];
        if (d->plain[i]) {
            char src[400];
            snprintf(src, sizeof src, "%s", d->lines[i]);
            gui_split_first_line(src, 90, 1, first, sizeof first);
        } else {
            gui_split_first_line(d->formatted[i], 90, 1, first, sizeof first);
        }
        if (i == editing) snprintf(line, sizeof line, "> %s <", first);
        else snprintf(line, sizeof line, "%s", first);
        font_draw(line, (float)(-font_width(line) / 2), (float)(i * 10 - 4 * 5), 0x000000);
    }
    glPopMatrix();
    glColor4f(1, 1, 1, 1);
    bl_draw(&d->buttons, mx, my);
}

static void sign_done(Screen *s, Game *g) {
    (void)s;
    game_display_screen(g, NULL);   /* close() writes the text back */
}

static void sign_key(Screen *s, Game *g, int key, uint32_t chr) {
    SignData *d = s->data;
    if (key == KEY_UP) d->edit_line = (d->edit_line - 1) & 3;
    if (key == KEY_DOWN || key == KEY_RETURN || key == 156) d->edit_line = (d->edit_line + 1) & 3;
    d->plain[d->edit_line] = 1;   /* signText[editLine] = new TextComponentString(s), whatever the key */
    char *line = d->lines[d->edit_line];
    size_t len = strlen(line);
    if (key == KEY_BACK && len > 0) {
        size_t k = len - 1;
        while (k > 0 && ((unsigned char)line[k] & 0xC0) == 0x80) k--;
        line[k] = 0;
    }
    /* ChatAllowedCharacters.isAllowedCharacter */
    if (!key && chr >= 32 && chr != 127 && chr != 0xA7) {
        char enc[5] = {0};
        if (chr < 0x80) enc[0] = (char)chr;
        else if (chr < 0x800) { enc[0] = (char)(0xC0 | chr >> 6); enc[1] = (char)(0x80 | (chr & 63)); }
        else if (chr < 0x10000) { enc[0] = (char)(0xE0 | chr >> 12); enc[1] = (char)(0x80 | (chr >> 6 & 63)); enc[2] = (char)(0x80 | (chr & 63)); }
        char tmp[400];
        snprintf(tmp, sizeof tmp, "%s%s", line, enc);
        if (font_width(tmp) <= 90 && strlen(tmp) < sizeof d->lines[0]) snprintf(line, sizeof d->lines[0], "%s", tmp);
    }
    if (key == KEY_ESCAPE) sign_done(s, g);
}

static void sign_action(Screen *s, Game *g, Button *b) {   /* GuiEditSign.actionPerformed */
    if (b->id == 0) sign_done(s, g);
}

static void sign_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    SignData *d = s->data;
    bl_press(&d->buttons, x, y, button, sign_action);
}

static void sign_closed(Screen *s, Game *g) {
    SignData *d = s->data;
    if (d) sign_save(d, g);
}

static void sign_close(Screen *s, Game *g) {
    SignData *d = s->data;
    (void)g;
    free(d);
    s->data = NULL;
}

static const ScreenClass SIGN_CLASS = {.name = "GuiEditSign", .init = sign_init, .draw = sign_draw, .tick = sign_tick,
    .key = sign_key, .mouse_down = sign_mouse_down, .close = sign_close, .pauses_game = 1, .closed = sign_closed};

Screen *screen_sign_editor(int x, int y, int z) {
    SignData *d = xcalloc(1, sizeof *d);
    d->x = x; d->y = y; d->z = z;
    sign_load(d, &g_game);
    return screen_new(&SIGN_CLASS, d);
}
