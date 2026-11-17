/* gui_command.c - GuiCommandBlock, GuiEditCommandBlockMinecart and GuiEditStructure.
 *
 * The screens edit the same NBT the vanilla server handlers write:
 *   command block (TileEntityCommandBlock / CommandBlockBaseLogic): Command, TrackOutput, LastOutput, auto,
 *     conditionMet; the mode is the block (command_block REDSTONE, repeating_command_block AUTO, chain_command_block
 *     SEQUENCE) and "conditional" is the block state (meta bit 8). Done = NetHandlerPlayServer "MC|AutoCmd".
 *   command block minecart (EntityMinecartCommandBlock): Command, TrackOutput, LastOutput. Done = "MC|AdvCmd" type 1.
 *   structure block (TileEntityStructure): name, author, metadata, posX/Y/Z (-32..32), sizeX/Y/Z (0..32), rotation,
 *     mirror, mode (also the block state), ignoreEntities, powered, showair, showboundingbox, integrity (0..1), seed.
 *     Done / SAVE / LOAD / DETECT = "MC|Struct" actions 1..4.
 * In single player the handlers run here directly against the world (EntityPlayer.canUseCommandBlock: creative +
 * commands allowed); on a server the vanilla payloads are sent. Structure template saving / loading / size detection
 * is delegated to g_structure_block_action (gui.h). */
#include "gui.h"
#include "gui_screens.h"
#include "net.h"
#include "commands.h"
#include "entity.h"
#include "tile_tick.h"
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

Nbt *nbt_clone(const Nbt *t);                              /* item.c */
void nbt_remove(Nbt *c, const char *name);                 /* nbt.c */

#ifndef KEY_NUMPADENTER
#define KEY_NUMPADENTER 156                                /* LWJGL KEY_NUMPADENTER */
#endif

int (*g_structure_block_action)(World *w, int x, int y, int z, int action) = NULL;

enum { ID_COMMAND_BLOCK = 137, ID_REPEATING_COMMAND_BLOCK = 210, ID_CHAIN_COMMAND_BLOCK = 211, ID_STRUCTURE_BLOCK = 255 };
enum { MODE_SEQUENCE, MODE_AUTO, MODE_REDSTONE };           /* TileEntityCommandBlock.Mode */

static void mark_tile_dirty(World *w, int x, int z) {
    Chunk *c = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
    if (c) c->is_modified = 1;
}

/* the text of a LastOutput JSON component without formatting (ITextComponent.getUnformattedText) */
static void unformatted(const char *json, char *out, size_t n) {
    char *s = net_text_format_json(json);
    if (!s) { snprintf(out, n, "%s", json); return; }
    net_strip_formatting(s);
    snprintf(out, n, "%s", s);
    free(s);
}

/* ================================================================== GuiCommandBlock / GuiEditCommandBlockMinecart */
typedef struct {
    ButtonList buttons;
    TextField command, output;
    TabCompleter tc;
    int minecart;              /* GuiEditCommandBlockMinecart */
    int x, y, z, entity_id;
    int track_output;          /* the logic's shouldTrackOutput, toggled live by "O" / "X" */
    int track_output_initial;  /* this.trackOutput: restored by Cancel */
    int mode, conditional, automatic;
    char last_output[1024];    /* unformatted LastOutput, "" = none */
    int loaded;                /* updateGui ran (the tile data arrived) */
    int first_init;
} CmdData;

/* reads the tile / entity into the screen state (the client-side logic after the server's update packet) */
static int cmd_read(CmdData *d, Game *g) {
    d->last_output[0] = 0;
    if (d->minecart) {
        Entity *e = g->world ? world_entity_by_id(g->world, d->entity_id) : NULL;
        Nbt *t = e ? entity_to_nbt(e, NULL) : NULL;
        if (!t) return 0;
        textfield_set(&d->command, nbt_string(t, "Command", ""));
        d->track_output = nbt_get(t, "TrackOutput") ? nbt_int(t, "TrackOutput", 1) != 0 : 1;
        const char *lo = nbt_string(t, "LastOutput", NULL);
        if (lo && lo[0]) unformatted(lo, d->last_output, sizeof d->last_output);
        d->tc.tx = floor_i(e->posX); d->tc.ty = floor_i(e->posY + 0.5); d->tc.tz = floor_i(e->posZ);
        nbt_free(t);
        return 1;
    }
    Nbt *t = g->world ? tile_get(g->world, d->x, d->y, d->z) : NULL;
    BState s = g->world ? world_get_state(g->world, d->x, d->y, d->z) : 0;
    int id;
    int meta = block_state_to_legacy(s, &id);
    if (id != ID_COMMAND_BLOCK && id != ID_REPEATING_COMMAND_BLOCK && id != ID_CHAIN_COMMAND_BLOCK) return 0;
    textfield_set(&d->command, t ? nbt_string(t, "Command", "") : "");
    d->track_output = t && nbt_get(t, "TrackOutput") ? nbt_int(t, "TrackOutput", 1) != 0 : 1;
    const char *lo = t ? nbt_string(t, "LastOutput", NULL) : NULL;
    if (lo && lo[0]) unformatted(lo, d->last_output, sizeof d->last_output);
    d->mode = id == ID_REPEATING_COMMAND_BLOCK ? MODE_AUTO : id == ID_CHAIN_COMMAND_BLOCK ? MODE_SEQUENCE : MODE_REDSTONE;
    d->conditional = (meta & 8) != 0;
    d->automatic = t ? nbt_int(t, "auto", 0) != 0 : 0;
    d->tc.tx = d->x; d->tc.ty = d->y; d->tc.tz = d->z;
    return 1;
}

static void cmd_update_output(CmdData *d) {   /* updateCmdOutput */
    Button *o = bl_find(&d->buttons, 4);
    if (d->track_output) {
        if (o) snprintf(o->label, sizeof o->label, "O");
        if (d->last_output[0]) textfield_set(&d->output, d->last_output);
    } else {
        if (o) snprintf(o->label, sizeof o->label, "X");
        textfield_set(&d->output, "-");
    }
}

static void cmd_update_labels(CmdData *d) {
    Button *b;
    if ((b = bl_find(&d->buttons, 5)))
        snprintf(b->label, sizeof b->label, "%s", i18n(d->mode == MODE_SEQUENCE ? "advMode.mode.sequence" :
                                                        d->mode == MODE_AUTO ? "advMode.mode.auto" : "advMode.mode.redstone"));
    if ((b = bl_find(&d->buttons, 6)))
        snprintf(b->label, sizeof b->label, "%s", i18n(d->conditional ? "advMode.mode.conditional" : "advMode.mode.unconditional"));
    if ((b = bl_find(&d->buttons, 7)))
        snprintf(b->label, sizeof b->label, "%s", i18n(d->automatic ? "advMode.mode.autoexec.bat" : "advMode.mode.redstoneTriggered"));
}

/* GuiCommandBlock.updateGui */
static void cmd_update_gui(CmdData *d, Game *g) {
    if (!cmd_read(d, g)) return;
    d->track_output_initial = d->track_output;   /* this.trackOutput = logic.shouldTrackOutput() */
    cmd_update_output(d);
    cmd_update_labels(d);
    for (int i = 0; i < d->buttons.n; i++) d->buttons.b[i].enabled = 1;
    d->loaded = 1;
}

static void cmd_init(Screen *s, Game *g) {
    CmdData *d = s->data;
    int w = s->width, h = s->height;
    bl_clear(&d->buttons);
    bl_add(&d->buttons, 0, w / 2 - 4 - 150, h / 4 + 120 + 12, 150, 20, i18n("gui.done"));
    bl_add(&d->buttons, 1, w / 2 + 4, h / 4 + 120 + 12, 150, 20, i18n("gui.cancel"));
    textfield_init(&d->command, w / 2 - 150, 50, 300, 20, 32500);
    d->command.focused = 1;
    if (d->minecart) {
        bl_add(&d->buttons, 4, w / 2 + 150 - 20, 150, 20, 20, "O");
        textfield_init(&d->output, w / 2 - 150, 150, 276, 20, 32500);
        d->output.enabled = 0;
        textfield_set(&d->output, "-");
        /* GuiEditCommandBlockMinecart.initGui reads the logic directly (on every init) */
        if (cmd_read(d, g)) {
            d->track_output_initial = d->track_output;
            cmd_update_output(d);
        }
        Button *done = bl_find(&d->buttons, 0);
        const char *p = d->command.text;
        while (*p == ' ') p++;
        if (done) done->enabled = *p != 0;
        return;
    }
    bl_add(&d->buttons, 4, w / 2 + 150 - 20, 135, 20, 20, "O");
    bl_add(&d->buttons, 5, w / 2 - 50 - 100 - 4, 165, 100, 20, i18n("advMode.mode.sequence"));
    bl_add(&d->buttons, 6, w / 2 - 50, 165, 100, 20, i18n("advMode.mode.unconditional"));
    bl_add(&d->buttons, 7, w / 2 + 50 + 4, 165, 100, 20, i18n("advMode.mode.redstoneTriggered"));
    textfield_init(&d->output, w / 2 - 150, 135, 276, 20, 32500);
    d->output.enabled = 0;
    textfield_set(&d->output, "-");
    for (int i = 0; i < d->buttons.n; i++) if (d->buttons.b[i].id != 1) d->buttons.b[i].enabled = 0;
    /* updateGui runs when the server's SPacketUpdateTileEntity 2 arrives (gui_command_block_updated); a world
     * nobody serves (a test's own) has its data already. A re-init after a resize starts empty again, like vanilla */
    if (d->first_init) { d->first_init = 0; if (!net_active()) cmd_update_gui(d, g); }
}

static void cmd_tick(Screen *s, Game *g) {
    CmdData *d = s->data;
    textfield_tick(&d->command);
    tabcomp_poll(&d->tc, &d->command);
    /* a block that disappeared (or is no command block any more) closes nothing in vanilla; keep the screen */
    (void)g;
}

static void cmd_draw(Screen *s, Game *g, int mx, int my, float partial) {
    (void)partial;
    CmdData *d = s->data;
    gui_draw_default_background(g);
    int w = s->width;
    font_draw_centered(i18n("advMode.setCommand"), w / 2, 20, 0xFFFFFF);
    gui_draw_string(i18n("advMode.command"), w / 2 - 150, 40, 0xA0A0A0);
    textfield_draw(&d->command);
    int y = 75, k = 0;
    static const char *const HELP[] = {"advMode.nearestPlayer", "advMode.randomPlayer", "advMode.allPlayers",
                                       "advMode.allEntities", "advMode.self"};
    for (int i = 0; i < 5; i++) gui_draw_string(i18n(HELP[i]), w / 2 - 140, y + k++ * FONT_HEIGHT, 0xA0A0A0);
    if (d->output.text[0]) {
        if (d->minecart) gui_draw_string(i18n("advMode.previousOutput"), w / 2 - 150, y + k * FONT_HEIGHT + 20, 0xA0A0A0);
        else gui_draw_string(i18n("advMode.previousOutput"), w / 2 - 150, y + k * FONT_HEIGHT + 1 + 4, 0xA0A0A0);
        textfield_draw(&d->output);
    }
    bl_draw(&d->buttons, mx, my);
}

/* the chat line of a handler, for the local player of a world nobody serves */
static void game_reply(void *ctx, const char *text) { game_chat((Game *)ctx, "%s", text); }

/* EntityPlayer.canUseCommandBlock for a player of a world the caller owns: creative and permission level 2, which
 * the caller has already decided (a server's op level, single player's allowCommands) */
static int player_can_edit_command_blocks(const Player *p, int perm_ok) { return p && p->game_type == 1 && perm_ok; }

/* the vanilla server's MC|AutoCmd handler for a command block tile, on world w for player p */
void command_block_apply(World *w, Player *p, int perm_ok, int x, int y, int z, const char *command, int track_output,
                         int mode, int conditional, int automatic, void (*reply)(void *ctx, const char *text), void *ctx) {
    if (!w) return;
    if (!player_can_edit_command_blocks(p, perm_ok)) { reply(ctx, i18n("advMode.notAllowed")); return; }
    Nbt *t = tile_get(w, x, y, z);
    if (!t) return;
    int id;
    int meta = block_state_to_legacy(world_get_state(w, x, y, z), &id);
    if (id != ID_COMMAND_BLOCK && id != ID_REPEATING_COMMAND_BLOCK && id != ID_CHAIN_COMMAND_BLOCK) return;
    /* the block follows the mode, keeping FACING and taking the new CONDITIONAL; the tile entity is kept */
    int nid = mode == MODE_SEQUENCE ? ID_CHAIN_COMMAND_BLOCK : mode == MODE_AUTO ? ID_REPEATING_COMMAND_BLOCK : ID_COMMAND_BLOCK;
    int nmeta = (meta & 7) | (conditional ? 8 : 0);
    Nbt *keep = nbt_clone(t);
    world_set_state(w, x, y, z, block_state_from_legacy(nid, nmeta), 2);
    t = tile_get_or_create(w, x, y, z);
    if (!t) { nbt_free(keep); return; }
    for (int i = 0; i < keep->count; i++) {
        const Nbt *c = keep->children[i];
        if (!c->name || !strcmp(c->name, "id") || !strcmp(c->name, "x") || !strcmp(c->name, "y") || !strcmp(c->name, "z")) continue;
        nbt_remove(t, c->name);
        nbt_add(t, nbt_clone(c));
    }
    nbt_free(keep);
    nbt_set_string(t, "Command", command);
    nbt_set_int(t, TAG_BYTE, "TrackOutput", track_output);
    if (!track_output) nbt_remove(t, "LastOutput");
    /* TileEntityCommandBlock.setAuto: switching auto on starts a non-chain block that is not powered */
    int was_auto = nbt_int(t, "auto", 0) != 0;
    nbt_set_int(t, TAG_BYTE, "auto", automatic);
    if (!was_auto && automatic && !nbt_int(t, "powered", 0) && mode != MODE_SEQUENCE) {
        int met = 1;   /* setConditionMet */
        if (conditional) {
            static const int DX[6] = {0, 0, 0, 0, -1, 1}, DY[6] = {-1, 1, 0, 0, 0, 0}, DZ[6] = {0, 0, -1, 1, 0, 0};
            int f = nmeta & 7;
            if (f > 5) f = 0;
            int bx = x - DX[f], by = y - DY[f], bz = z - DZ[f];   /* the block behind (opposite FACING) */
            int bid;
            block_state_to_legacy(world_get_state(w, bx, by, bz), &bid);
            Nbt *bt = tile_get(w, bx, by, bz);
            met = (bid == ID_COMMAND_BLOCK || bid == ID_REPEATING_COMMAND_BLOCK || bid == ID_CHAIN_COMMAND_BLOCK) && bt &&
                  nbt_int(bt, "SuccessCount", 0) > 0;
        }
        nbt_set_int(t, TAG_BYTE, "conditionMet", met);
        const Block *b = block_by_id(nid);
        if (b) world_schedule_update(w, x, y, z, b, 1, 0);   /* BlockCommandBlock.tickRate = 1 */
    }
    mark_tile_dirty(w, x, z);
    if (command[0]) reply(ctx, i18n_fmt("advMode.setCommand.success", command));
}

static void cmd_apply_block(CmdData *d, Game *g) {
    command_block_apply(g->world, g->player, g->world && g->world->info.allow_commands, d->x, d->y, d->z, d->command.text,
                        d->track_output, d->mode, d->conditional, d->automatic, game_reply, g);
}

/* the vanilla server's MC|AdvCmd handler for a command block minecart: the cart's CommandBlockBaseLogic gets the new
 * command and trackOutput (and loses LastOutput when tracking is off), in place */
void command_minecart_apply(World *w, Player *p, int perm_ok, int entity_id, const char *command, int track_output,
                            void (*reply)(void *ctx, const char *text), void *ctx) {
    if (!w) return;
    if (!player_can_edit_command_blocks(p, perm_ok)) { reply(ctx, i18n("advMode.notAllowed")); return; }
    Entity *e = world_entity_by_id(w, entity_id);
    Nbt *t = e ? minecart_command_nbt(e) : NULL;
    if (!t) return;
    nbt_set_string(t, "Command", command);
    nbt_set_int(t, TAG_BYTE, "TrackOutput", track_output);
    if (!track_output) nbt_remove(t, "LastOutput");
    reply(ctx, i18n_fmt("advMode.setCommand.success", command));
}

static void cmd_apply_minecart(CmdData *d, Game *g) {
    command_minecart_apply(g->world, g->player, g->world && g->world->info.allow_commands, d->entity_id, d->command.text,
                           d->track_output, game_reply, g);
}

static void cmd_send_block_payload(CmdData *d) {   /* CPacketCustomPayload "MC|AutoCmd" */
    Buf b = {0};
    pw_i32(&b, d->x); pw_i32(&b, d->y); pw_i32(&b, d->z);   /* CommandBlockBaseLogic.fillInInfo */
    pw_string(&b, d->command.text);
    pw_bool(&b, d->track_output);
    pw_string(&b, d->mode == MODE_SEQUENCE ? "SEQUENCE" : d->mode == MODE_AUTO ? "AUTO" : "REDSTONE");
    pw_bool(&b, d->conditional);
    pw_bool(&b, d->automatic);
    net_send_custom_payload("MC|AutoCmd", b.data, b.len);
    buf_free(&b);
}

static void cmd_action(Screen *s, Game *g, int id) {
    CmdData *d = s->data;
    Button *b = bl_find(&d->buttons, id);
    if (!b || !b->enabled) return;
    switch (id) {
    case 1:   /* Cancel: the logic's trackOutput goes back to what it was */
        d->track_output = d->track_output_initial;
        game_display_screen(g, NULL);
        return;
    case 0:
        if (d->minecart) {
            if (net_active()) net_send_command_minecart(d->entity_id, d->command.text, d->track_output);
            else cmd_apply_minecart(d, g);
        } else {
            if (net_active()) cmd_send_block_payload(d);
            else cmd_apply_block(d, g);
        }
        game_display_screen(g, NULL);
        return;
    case 4: d->track_output = !d->track_output; cmd_update_output(d); return;
    case 5: d->mode = d->mode == MODE_SEQUENCE ? MODE_AUTO : d->mode == MODE_AUTO ? MODE_REDSTONE : MODE_SEQUENCE; cmd_update_labels(d); return;
    case 6: d->conditional = !d->conditional; cmd_update_labels(d); return;
    case 7: d->automatic = !d->automatic; cmd_update_labels(d); return;
    default: return;
    }
}

static void cmd_key(Screen *s, Game *g, int key, uint32_t chr) {
    CmdData *d = s->data;
    tabcomp_key(&d->tc, &d->command, key);
    if (key != KEY_TAB) textfield_key(&d->command, key, chr);
    textfield_key(&d->output, key, chr);
    if (d->minecart) {
        Button *done = bl_find(&d->buttons, 0);
        const char *p = d->command.text;
        while (*p == ' ') p++;
        if (done) done->enabled = *p != 0;
    }
    if (key == KEY_RETURN || key == KEY_NUMPADENTER) cmd_action(s, g, 0);
    else if (key == KEY_ESCAPE) cmd_action(s, g, 1);
}

static void cmd_button_action(Screen *s, Game *g, Button *b) { cmd_action(s, g, b->id); }

static void cmd_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    CmdData *d = s->data;
    /* GuiCommandBlock / GuiEditCommandBlockMinecart.mouseClicked: super.mouseClicked, then the two fields' -
     * [forgegui5] whatever the loop did (Done / Cancel close the screen; the fields of the old object still take the
     * press and their focus, as vanilla's do) */
    if (bl_press(&d->buttons, x, y, button, cmd_button_action) == 2) return;
    textfield_click(&d->command, x, y, button);
    textfield_click(&d->output, x, y, button);
}

static void generic_free(Screen *s, Game *g) { (void)g; free(s->data); s->data = NULL; }

static const ScreenClass COMMAND_BLOCK_CLASS = {"GuiCommandBlock", cmd_init, cmd_draw, cmd_tick, cmd_key, cmd_mouse_down,
                                                NULL, NULL, NULL, generic_free, 1, NULL};
static const ScreenClass COMMAND_MINECART_CLASS = {"GuiEditCommandBlockMinecart", cmd_init, cmd_draw, cmd_tick, cmd_key,
                                                   cmd_mouse_down, NULL, NULL, NULL, generic_free, 1, NULL};

/* NetHandlerPlayClient.handleUpdateTileEntity: a command block's packet with GuiCommandBlock open runs updateGui */
void gui_command_block_updated(Game *g, int x, int y, int z) {
    Screen *s = g ? g->screen : NULL;
    if (!s || s->cls != &COMMAND_BLOCK_CLASS) return;
    CmdData *d = s->data;
    if (d->x == x && d->y == y && d->z == z) cmd_update_gui(d, g);
}

Screen *screen_command_block(int x, int y, int z) {
    CmdData *d = xcalloc(1, sizeof *d);
    d->x = x; d->y = y; d->z = z;
    d->mode = MODE_REDSTONE;
    d->first_init = 1;
    d->tc.has_target_block = 1;
    return screen_new(&COMMAND_BLOCK_CLASS, d);
}

Screen *screen_command_block_minecart(int entity_id) {
    CmdData *d = xcalloc(1, sizeof *d);
    d->minecart = 1;
    d->entity_id = entity_id;
    d->tc.has_target_block = 1;
    return screen_new(&COMMAND_MINECART_CLASS, d);
}

/* ================================================================== GuiEditStructure */
enum { SM_SAVE, SM_LOAD, SM_CORNER, SM_DATA };                                   /* TileEntityStructure.Mode */
static const char *const MODE_NAMES[4] = {"SAVE", "LOAD", "CORNER", "DATA"};
static const char *const MODE_KEYS[4] = {"save", "load", "corner", "data"};
static const char *const ROT_NAMES[4] = {"NONE", "CLOCKWISE_90", "CLOCKWISE_180", "COUNTERCLOCKWISE_90"};
static const char *const MIRROR_NAMES[3] = {"NONE", "LEFT_RIGHT", "FRONT_BACK"};

enum { F_NAME, F_POSX, F_POSY, F_POSZ, F_SIZEX, F_SIZEY, F_SIZEZ, F_INTEGRITY, F_SEED, F_DATA, F_COUNT };

typedef struct {
    char name[128], author[64], metadata[256];
    int pos[3], size[3];
    int rotation, mirror, mode;
    int ignore_entities, show_air, show_bb;
    float integrity;
    int64_t seed;
} StructTile;

typedef struct {
    ButtonList buttons;
    TextField f[F_COUNT];
    int visible[F_COUNT];
    int x, y, z;
    StructTile tile;          /* the client tile: rotation, mirror, mode and the toggles change live */
    StructTile initial;       /* the values Cancel writes back */
} StructData;

static int find_name(const char *const *names, int n, const char *s, int def) {
    for (int i = 0; i < n; i++) if (!strcmp(names[i], s)) return i;
    return def;
}

static int clampi_(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

/* ChatAllowedCharacters.ILLEGAL_STRUCTURE_CHARACTERS -> '_' (TileEntityStructure.setName) */
static int illegal_structure_char(uint32_t c) {
    return c == '.' || c == '\n' || c == '\r' || c == '\t' || c == 0 || c == '\f' || c == '`' || c == '?' || c == '*' ||
           c == '\\' || c == '<' || c == '>' || c == '|' || c == '"';
}

/* TileEntityStructure.readFromNBT, with the constructor defaults for a tile that was never written */
static void struct_read_w(StructTile *st, World *w, int x, int y, int z) {
    memset(st, 0, sizeof *st);
    st->pos[1] = 1;
    st->mode = SM_DATA;
    st->ignore_entities = 1;
    st->show_bb = 1;
    st->integrity = 1.0f;
    Nbt *t = w ? tile_get(w, x, y, z) : NULL;
    if (!t || !nbt_get(t, "mode")) {
        /* a fresh tile: the block state carries the mode it was placed with */
        int id, meta = w ? block_state_to_legacy(world_get_state(w, x, y, z), &id) : 3;
        st->mode = meta >= 0 && meta < 4 ? meta : SM_DATA;
        if (!t) return;
    }
    snprintf(st->name, sizeof st->name, "%s", nbt_string(t, "name", ""));
    for (char *p = st->name; *p; p++) if (illegal_structure_char((unsigned char)*p)) *p = '_';
    snprintf(st->author, sizeof st->author, "%s", nbt_string(t, "author", ""));
    snprintf(st->metadata, sizeof st->metadata, "%s", nbt_string(t, "metadata", ""));
    if (nbt_get(t, "posX") || nbt_get(t, "posY") || nbt_get(t, "posZ")) {
        st->pos[0] = clampi_((int)nbt_int(t, "posX", 0), -32, 32);
        st->pos[1] = clampi_((int)nbt_int(t, "posY", 0), -32, 32);
        st->pos[2] = clampi_((int)nbt_int(t, "posZ", 0), -32, 32);
    }
    st->size[0] = clampi_((int)nbt_int(t, "sizeX", 0), 0, 32);
    st->size[1] = clampi_((int)nbt_int(t, "sizeY", 0), 0, 32);
    st->size[2] = clampi_((int)nbt_int(t, "sizeZ", 0), 0, 32);
    st->rotation = find_name(ROT_NAMES, 4, nbt_string(t, "rotation", ""), 0);
    st->mirror = find_name(MIRROR_NAMES, 3, nbt_string(t, "mirror", ""), 0);
    if (nbt_get(t, "mode")) st->mode = find_name(MODE_NAMES, 4, nbt_string(t, "mode", ""), SM_DATA);
    if (nbt_get(t, "ignoreEntities")) st->ignore_entities = nbt_int(t, "ignoreEntities", 0) != 0;
    st->show_air = nbt_int(t, "showair", 0) != 0;
    if (nbt_get(t, "showboundingbox")) st->show_bb = nbt_int(t, "showboundingbox", 0) != 0;
    if (nbt_get(t, "integrity")) st->integrity = (float)nbt_double(t, "integrity", 1.0);
    st->seed = nbt_int(t, "seed", 0);
}

/* TileEntityStructure.writeToNBT */
static void struct_write(const StructTile *st, Nbt *t) {
    nbt_set_string(t, "name", st->name);
    nbt_set_string(t, "author", st->author);
    nbt_set_string(t, "metadata", st->metadata);
    nbt_set_int(t, TAG_INT, "posX", st->pos[0]);
    nbt_set_int(t, TAG_INT, "posY", st->pos[1]);
    nbt_set_int(t, TAG_INT, "posZ", st->pos[2]);
    nbt_set_int(t, TAG_INT, "sizeX", st->size[0]);
    nbt_set_int(t, TAG_INT, "sizeY", st->size[1]);
    nbt_set_int(t, TAG_INT, "sizeZ", st->size[2]);
    nbt_set_string(t, "rotation", ROT_NAMES[st->rotation]);
    nbt_set_string(t, "mirror", MIRROR_NAMES[st->mirror]);
    nbt_set_string(t, "mode", MODE_NAMES[st->mode]);
    nbt_set_int(t, TAG_BYTE, "ignoreEntities", st->ignore_entities);
    if (!nbt_get(t, "powered")) nbt_set_int(t, TAG_BYTE, "powered", 0);
    nbt_set_int(t, TAG_BYTE, "showair", st->show_air);
    nbt_set_int(t, TAG_BYTE, "showboundingbox", st->show_bb);
    nbt_set_double(t, TAG_FLOAT, "integrity", (double)st->integrity);
    nbt_set_int(t, TAG_LONG, "seed", st->seed);
}

static void struct_read(StructTile *st, Game *g, int x, int y, int z) { struct_read_w(st, g->world, x, y, z); }

/* TileEntityStructure.setMode: the block state follows the mode (flag 2) */
static void struct_set_block_mode_w(World *w, int x, int y, int z, int mode) {
    if (!w) return;
    int id;
    block_state_to_legacy(world_get_state(w, x, y, z), &id);
    if (id != ID_STRUCTURE_BLOCK) return;
    Nbt *keep = tile_get(w, x, y, z);
    keep = keep ? nbt_clone(keep) : NULL;
    world_set_state(w, x, y, z, block_state_from_legacy(ID_STRUCTURE_BLOCK, mode), 2);
    if (keep) {   /* the same block id keeps its tile; restore it anyway in case the world dropped it */
        Nbt *t = tile_get_or_create(w, x, y, z);
        if (t && !nbt_get(t, "mode")) {
            for (int i = 0; i < keep->count; i++) {
                const Nbt *c = keep->children[i];
                if (!c->name || !strcmp(c->name, "id") || !strcmp(c->name, "x") || !strcmp(c->name, "y") || !strcmp(c->name, "z")) continue;
                nbt_remove(t, c->name);
                nbt_add(t, nbt_clone(c));
            }
        }
        nbt_free(keep);
    }
}

static void struct_set_block_mode(Game *g, int x, int y, int z, int mode) {
    if (net_active()) return;   /* on a server this only changes the client copy of the block */
    struct_set_block_mode_w(g->world, x, y, z, mode);
}

/* DecimalFormat("0.0###") */
static void format_integrity(float v, char *out, size_t n) {
    snprintf(out, n, "%.4f", (double)v);
    size_t l = strlen(out);
    while (l > 0 && out[l - 1] == '0' && l >= 2 && out[l - 2] != '.') out[--l] = 0;
}

static int parse_java_int(const char *s, int *out) {   /* Integer.parseInt */
    if (!*s) return 0;
    const char *p = s;
    if (*p == '-' || *p == '+') p++;
    if (!*p) return 0;
    for (const char *q = p; *q; q++) if (!isdigit((unsigned char)*q)) return 0;
    errno = 0;
    long long v = strtoll(s, NULL, 10);
    if (errno || v < INT_MIN || v > INT_MAX) return 0;
    *out = (int)v;
    return 1;
}
static int parse_coordinate(const char *s) { int v; return parse_java_int(s, &v) ? v : 0; }

static int64_t parse_seed(const char *s) {            /* Long.valueOf, 0 on error */
    const char *p = s;
    if (*p == '-' || *p == '+') p++;
    if (!*p) return 0;
    for (const char *q = p; *q; q++) if (!isdigit((unsigned char)*q)) return 0;
    errno = 0;
    long long v = strtoll(s, NULL, 10);
    return errno ? 0 : (int64_t)v;
}

static float parse_integrity(const char *s) {         /* Float.valueOf, 1.0 on error */
    char buf[64];
    snprintf(buf, sizeof buf, "%s", s);
    char *b = buf;
    while (*b && (unsigned char)*b <= ' ') b++;       /* Java trims whitespace */
    size_t l = strlen(b);
    while (l && (unsigned char)b[l - 1] <= ' ') b[--l] = 0;
    if (l && strchr("fFdD", b[l - 1])) b[--l] = 0;    /* optional float / double suffix */
    if (!l) return 1.0f;
    char *end;
    float v = strtof(b, &end);
    return *end ? 1.0f : v;
}

static void struct_update_buttons(StructData *d) {
    Button *b;
    if ((b = bl_find(&d->buttons, 20))) snprintf(b->label, sizeof b->label, "%s", i18n(!d->tile.ignore_entities ? "options.on" : "options.off"));
    if ((b = bl_find(&d->buttons, 22))) snprintf(b->label, sizeof b->label, "%s", i18n(d->tile.show_air ? "options.on" : "options.off"));
    if ((b = bl_find(&d->buttons, 23))) snprintf(b->label, sizeof b->label, "%s", i18n(d->tile.show_bb ? "options.on" : "options.off"));
    if ((b = bl_find(&d->buttons, 21))) snprintf(b->label, sizeof b->label, "%s", d->tile.mirror == 0 ? "|" : d->tile.mirror == 1 ? "< >" : "^ v");
}

static void struct_update_rotation(StructData *d) {   /* updateDirectionButtons */
    for (int i = 0; i < 4; i++) {
        Button *b = bl_find(&d->buttons, 11 + i);
        if (b) b->enabled = d->tile.rotation != i;
    }
}

/* updateMode: which fields and buttons each mode shows, and the focused field */
static void struct_update_mode(StructData *d) {
    for (int i = 0; i < F_COUNT; i++) { d->f[i].focused = 0; d->visible[i] = 0; }
    static const int OPT[] = {9, 10, 19, 20, 21, 11, 12, 13, 14, 22, 23};
    for (size_t i = 0; i < sizeof OPT / sizeof OPT[0]; i++) { Button *b = bl_find(&d->buttons, OPT[i]); if (b) b->visible = 0; }
    Button *b;
    switch (d->tile.mode) {
    case SM_SAVE:
        d->visible[F_NAME] = 1; d->f[F_NAME].focused = 1;
        d->visible[F_POSX] = d->visible[F_POSY] = d->visible[F_POSZ] = 1;
        d->visible[F_SIZEX] = d->visible[F_SIZEY] = d->visible[F_SIZEZ] = 1;
        if ((b = bl_find(&d->buttons, 9))) b->visible = 1;
        if ((b = bl_find(&d->buttons, 19))) b->visible = 1;
        if ((b = bl_find(&d->buttons, 20))) b->visible = 1;
        if ((b = bl_find(&d->buttons, 22))) b->visible = 1;
        break;
    case SM_LOAD:
        d->visible[F_NAME] = 1; d->f[F_NAME].focused = 1;
        d->visible[F_POSX] = d->visible[F_POSY] = d->visible[F_POSZ] = 1;
        d->visible[F_INTEGRITY] = d->visible[F_SEED] = 1;
        for (int id = 10; id <= 14; id++) if ((b = bl_find(&d->buttons, id))) b->visible = 1;
        if ((b = bl_find(&d->buttons, 20))) b->visible = 1;
        if ((b = bl_find(&d->buttons, 21))) b->visible = 1;
        if ((b = bl_find(&d->buttons, 23))) b->visible = 1;
        struct_update_rotation(d);
        break;
    case SM_CORNER:
        d->visible[F_NAME] = 1; d->f[F_NAME].focused = 1;
        break;
    default:
        d->visible[F_DATA] = 1; d->f[F_DATA].focused = 1;
        break;
    }
    if ((b = bl_find(&d->buttons, 18))) {
        char key[64];
        snprintf(key, sizeof key, "structure_block.mode.%s", MODE_KEYS[d->tile.mode]);
        snprintf(b->label, sizeof b->label, "%s", i18n(key));
    }
}

static void struct_init(Screen *s, Game *g) {
    (void)g;
    StructData *d = s->data;
    int w = s->width;
    bl_clear(&d->buttons);
    bl_add(&d->buttons, 0, w / 2 - 4 - 150, 210, 150, 20, i18n("gui.done"));
    bl_add(&d->buttons, 1, w / 2 + 4, 210, 150, 20, i18n("gui.cancel"));
    bl_add(&d->buttons, 9, w / 2 + 4 + 100, 185, 50, 20, i18n("structure_block.button.save"));
    bl_add(&d->buttons, 10, w / 2 + 4 + 100, 185, 50, 20, i18n("structure_block.button.load"));
    bl_add(&d->buttons, 18, w / 2 - 4 - 150, 185, 50, 20, "MODE");
    bl_add(&d->buttons, 19, w / 2 + 4 + 100, 120, 50, 20, i18n("structure_block.button.detect_size"));
    bl_add(&d->buttons, 20, w / 2 + 4 + 100, 160, 50, 20, "ENTITIES");
    bl_add(&d->buttons, 21, w / 2 - 20, 185, 40, 20, "MIRROR");
    bl_add(&d->buttons, 22, w / 2 + 4 + 100, 80, 50, 20, "SHOWAIR");
    bl_add(&d->buttons, 23, w / 2 + 4 + 100, 80, 50, 20, "SHOWBB");
    bl_add(&d->buttons, 11, w / 2 - 1 - 40 - 1 - 40 - 20, 185, 40, 20, "0");
    bl_add(&d->buttons, 12, w / 2 - 1 - 40 - 20, 185, 40, 20, "90");
    bl_add(&d->buttons, 13, w / 2 + 1 + 20, 185, 40, 20, "180");
    bl_add(&d->buttons, 14, w / 2 + 1 + 40 + 1 + 20, 185, 40, 20, "270");
    /* the text fields are re-created from the tile on every initGui (a resize drops typed values, like vanilla) */
    const StructTile *st = &d->initial;
    char buf[64];
    textfield_init(&d->f[F_NAME], w / 2 - 152, 40, 300, 20, 64);
    textfield_set(&d->f[F_NAME], st->name);
    static const int XS[3] = {-152, -72, 8};
    for (int i = 0; i < 3; i++) {
        textfield_init(&d->f[F_POSX + i], w / 2 + XS[i], 80, 80, 20, 15);
        snprintf(buf, sizeof buf, "%d", st->pos[i]);
        textfield_set(&d->f[F_POSX + i], buf);
        textfield_init(&d->f[F_SIZEX + i], w / 2 + XS[i], 120, 80, 20, 15);
        snprintf(buf, sizeof buf, "%d", st->size[i]);
        textfield_set(&d->f[F_SIZEX + i], buf);
    }
    textfield_init(&d->f[F_INTEGRITY], w / 2 - 152, 120, 80, 20, 15);
    format_integrity(st->integrity, buf, sizeof buf);
    textfield_set(&d->f[F_INTEGRITY], buf);
    textfield_init(&d->f[F_SEED], w / 2 - 72, 120, 80, 20, 31);
    snprintf(buf, sizeof buf, "%lld", (long long)st->seed);
    textfield_set(&d->f[F_SEED], buf);
    textfield_init(&d->f[F_DATA], w / 2 - 152, 120, 240, 20, 128);
    textfield_set(&d->f[F_DATA], st->metadata);
    struct_update_buttons(d);
    struct_update_rotation(d);
    struct_update_mode(d);
}

static void struct_tick(Screen *s, Game *g) {
    (void)g;
    StructData *d = s->data;
    for (int i = 0; i < F_COUNT; i++) textfield_tick(&d->f[i]);
}

/* sendToServer(action): the MC|Struct payload, or the integrated server's handler in single player */
static int struct_send(StructData *d, Game *g, int action) {
    int pos[3], size[3];
    for (int i = 0; i < 3; i++) {
        pos[i] = parse_coordinate(d->f[F_POSX + i].text);
        size[i] = parse_coordinate(d->f[F_SIZEX + i].text);
    }
    float integrity = parse_integrity(d->f[F_INTEGRITY].text);
    int64_t seed = parse_seed(d->f[F_SEED].text);
    if (net_active()) {
        Buf b = {0};
        pw_i32(&b, d->x); pw_i32(&b, d->y); pw_i32(&b, d->z);   /* writeCoordinates */
        pw_u8(&b, action);
        pw_string(&b, MODE_NAMES[d->tile.mode]);
        pw_string(&b, d->f[F_NAME].text);
        for (int i = 0; i < 3; i++) pw_i32(&b, pos[i]);
        for (int i = 0; i < 3; i++) pw_i32(&b, size[i]);
        pw_string(&b, MIRROR_NAMES[d->tile.mirror]);
        pw_string(&b, ROT_NAMES[d->tile.rotation]);
        pw_string(&b, d->f[F_DATA].text);
        pw_bool(&b, d->tile.ignore_entities);
        pw_bool(&b, d->tile.show_air);
        pw_bool(&b, d->tile.show_bb);
        pw_f32(&b, integrity);
        pw_varlong(&b, seed);
        net_send_custom_payload("MC|Struct", b.data, b.len);
        buf_free(&b);
        return 1;
    }
    structure_block_apply(g->world, g->player, g->world && g->world->info.allow_commands, d->x, d->y, d->z, action,
                          MODE_NAMES[d->tile.mode], d->f[F_NAME].text, pos, size, MIRROR_NAMES[d->tile.mirror],
                          ROT_NAMES[d->tile.rotation], d->f[F_DATA].text, d->tile.ignore_entities, d->tile.show_air,
                          d->tile.show_bb, integrity, seed, game_reply, g);
    return 1;
}

/* NetHandlerPlayServer "MC|Struct" on world w for player p: the tile takes the sent values (the names are the
 * enum constants' names, as the payload carries them) and actions 2..4 save, load or detect the size */
void structure_block_apply(World *w, Player *p, int perm_ok, int x, int y, int z, int action, const char *mode,
                           const char *name, const int pos[3], const int size[3], const char *mirror, const char *rotation,
                           const char *metadata, int ignore_entities, int show_air, int show_bb, float integrity, int64_t seed,
                           void (*reply)(void *ctx, const char *text), void *ctx) {
    if (!w || !player_can_edit_command_blocks(p, perm_ok)) return;
    int id;
    block_state_to_legacy(world_get_state(w, x, y, z), &id);
    Nbt *t = id == ID_STRUCTURE_BLOCK ? tile_get_or_create(w, x, y, z) : NULL;
    if (!t) return;
    StructTile st;
    struct_read_w(&st, w, x, y, z);
    st.mode = find_name(MODE_NAMES, 4, mode, st.mode);
    snprintf(st.name, sizeof st.name, "%s", name);
    for (char *q = st.name; *q; q++) if (illegal_structure_char((unsigned char)*q)) *q = '_';
    for (int i = 0; i < 3; i++) { st.pos[i] = clampi_(pos[i], -32, 32); st.size[i] = clampi_(size[i], 0, 32); }
    st.mirror = find_name(MIRROR_NAMES, 3, mirror, st.mirror);
    st.rotation = find_name(ROT_NAMES, 4, rotation, st.rotation);
    snprintf(st.metadata, sizeof st.metadata, "%s", metadata);
    st.ignore_entities = ignore_entities;
    st.show_air = show_air;
    st.show_bb = show_bb;
    st.integrity = integrity < 0.0f ? 0.0f : integrity > 1.0f ? 1.0f : integrity;
    st.seed = seed;
    struct_write(&st, t);
    struct_set_block_mode_w(w, x, y, z, st.mode);
    if (action >= 2 && action <= 4) {
        int r = g_structure_block_action ? g_structure_block_action(w, x, y, z, action) : 0;
        const char *key;
        if (action == 2) key = r > 0 ? "structure_block.save_success" : "structure_block.save_failure";
        else if (action == 3) key = r > 0 ? "structure_block.load_success" : r < 0 ? "structure_block.load_prepare" : "structure_block.load_not_found";
        else key = r > 0 ? "structure_block.size_success" : "structure_block.size_failure";
        if (action == 4 && r <= 0) reply(ctx, i18n(key));
        else reply(ctx, i18n_fmt(key, st.name));
    }
    mark_tile_dirty(w, x, z);
}

static void struct_restore(StructData *d, Game *g) {   /* Cancel: the tile gets its original live values back */
    struct_set_block_mode(g, d->x, d->y, d->z, d->initial.mode);
    d->tile = d->initial;
}

static void struct_action(Screen *s, Game *g, int id) {
    StructData *d = s->data;
    Button *b = bl_find(&d->buttons, id);
    if (!b || !b->enabled) return;
    switch (id) {
    case 1: struct_restore(d, g); game_display_screen(g, NULL); return;
    case 0: if (struct_send(d, g, 1)) game_display_screen(g, NULL); return;
    case 9: if (d->tile.mode == SM_SAVE) { struct_send(d, g, 2); game_display_screen(g, NULL); } return;
    case 10: if (d->tile.mode == SM_LOAD) { struct_send(d, g, 3); game_display_screen(g, NULL); } return;
    case 11: case 12: case 13: case 14:
        d->tile.rotation = id == 11 ? 0 : id == 12 ? 1 : id == 13 ? 2 : 3;
        struct_update_rotation(d);
        return;
    case 18:   /* nextMode: SAVE -> LOAD -> CORNER -> DATA -> SAVE */
        d->tile.mode = (d->tile.mode + 1) % 4;
        struct_set_block_mode(g, d->x, d->y, d->z, d->tile.mode);
        struct_update_mode(d);
        return;
    case 19: if (d->tile.mode == SM_SAVE) { struct_send(d, g, 4); game_display_screen(g, NULL); } return;
    case 20: d->tile.ignore_entities = !d->tile.ignore_entities; struct_update_buttons(d); return;
    case 22: d->tile.show_air = !d->tile.show_air; struct_update_buttons(d); return;
    case 23: d->tile.show_bb = !d->tile.show_bb; struct_update_buttons(d); return;
    case 21: d->tile.mirror = (d->tile.mirror + 1) % 3; struct_update_buttons(d); return;
    default: return;
    }
}

static void struct_key(Screen *s, Game *g, int key, uint32_t chr) {
    StructData *d = s->data;
    /* isValidCharacterForName: navigation keys always pass, the illegal characters never reach the name */
    int name_ok = key != 0 || !illegal_structure_char(chr);
    for (int i = 0; i < F_COUNT; i++) {
        if (!d->visible[i]) continue;
        if (i == F_NAME && !name_ok) continue;
        if (key == KEY_TAB) continue;
        textfield_key(&d->f[i], key, chr);
    }
    if (key == KEY_TAB) {
        /* focus moves to the next visible field of the tab order, wrapping around */
        int cur = -1, next = -1;
        for (int i = 0; i < F_COUNT; i++) {
            if (cur >= 0 && d->visible[i]) { next = i; break; }
            if (d->f[i].focused && d->visible[i]) cur = i;
        }
        if (cur >= 0 && next < 0)
            for (int i = 0; i < F_COUNT; i++) if (d->visible[i] && i != cur) { next = i; break; }
        if (next >= 0 && next != cur) { d->f[cur].focused = 0; d->f[next].focused = 1; }
    }
    if (key == KEY_RETURN || key == KEY_NUMPADENTER) struct_action(s, g, 0);
    else if (key == KEY_ESCAPE) struct_action(s, g, 1);
}

static void struct_button_action(Screen *s, Game *g, Button *b) { struct_action(s, g, b->id); }

static void struct_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    StructData *d = s->data;
    /* GuiEditStructure.mouseClicked: super.mouseClicked, then each visible field's - [forgegui5] whatever the loop
     * did, on this screen object (2 only outside a press: its data gone) */
    if (bl_press(&d->buttons, x, y, button, struct_button_action) == 2) return;
    for (int i = 0; i < F_COUNT; i++) if (d->visible[i]) textfield_click(&d->f[i], x, y, button);
}

static void struct_draw(Screen *s, Game *g, int mx, int my, float partial) {
    (void)partial;
    StructData *d = s->data;
    gui_draw_default_background(g);
    int w = s->width, mode = d->tile.mode;
    font_draw_centered(i18n("tile.structureBlock.name"), w / 2, 10, 0xFFFFFF);
    if (mode != SM_DATA) {
        gui_draw_string(i18n("structure_block.structure_name"), w / 2 - 153, 30, 0xA0A0A0);
        textfield_draw(&d->f[F_NAME]);
    }
    if (mode == SM_LOAD || mode == SM_SAVE) {
        gui_draw_string(i18n("structure_block.position"), w / 2 - 153, 70, 0xA0A0A0);
        for (int i = 0; i < 3; i++) textfield_draw(&d->f[F_POSX + i]);
        const char *t = i18n("structure_block.include_entities");
        gui_draw_string(t, w / 2 + 154 - font_width(t), 150, 0xA0A0A0);
    }
    if (mode == SM_SAVE) {
        gui_draw_string(i18n("structure_block.size"), w / 2 - 153, 110, 0xA0A0A0);
        for (int i = 0; i < 3; i++) textfield_draw(&d->f[F_SIZEX + i]);
        const char *t = i18n("structure_block.detect_size");
        gui_draw_string(t, w / 2 + 154 - font_width(t), 110, 0xA0A0A0);
        t = i18n("structure_block.show_air");
        gui_draw_string(t, w / 2 + 154 - font_width(t), 70, 0xA0A0A0);
    }
    if (mode == SM_LOAD) {
        gui_draw_string(i18n("structure_block.integrity"), w / 2 - 153, 110, 0xA0A0A0);
        textfield_draw(&d->f[F_INTEGRITY]);
        textfield_draw(&d->f[F_SEED]);
        const char *t = i18n("structure_block.show_boundingbox");
        gui_draw_string(t, w / 2 + 154 - font_width(t), 70, 0xA0A0A0);
    }
    if (mode == SM_DATA) {
        gui_draw_string(i18n("structure_block.custom_data"), w / 2 - 153, 110, 0xA0A0A0);
        textfield_draw(&d->f[F_DATA]);
    }
    char key[64];
    snprintf(key, sizeof key, "structure_block.mode_info.%s", MODE_KEYS[mode]);
    gui_draw_string(i18n(key), w / 2 - 153, 174, 0xA0A0A0);
    bl_draw(&d->buttons, mx, my);
}

/* doesGuiPauseGame = false */
static const ScreenClass STRUCTURE_CLASS = {"GuiEditStructure", struct_init, struct_draw, struct_tick, struct_key,
                                            struct_mouse_down, NULL, NULL, NULL, generic_free, 0, NULL};

Screen *screen_structure_block(int x, int y, int z) {
    Game *g = &g_game;
    StructData *d = xcalloc(1, sizeof *d);
    d->x = x; d->y = y; d->z = z;
    struct_read(&d->initial, g, x, y, z);
    d->tile = d->initial;
    return screen_new(&STRUCTURE_CLASS, d);
}
