/* options.c - GameSettings load/save (options.txt, same format as vanilla 1.12.2) and key binding state. */
#include "options.h"
#include "platform.h"
#include "util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

Options g_options;

static const struct { const char *name, *category; int code; } KEY_DEFAULTS[KB_COUNT] = {
    [KB_ATTACK] = {"key.attack", "key.categories.gameplay", -100},
    [KB_USE] = {"key.use", "key.categories.gameplay", -99},
    [KB_FORWARD] = {"key.forward", "key.categories.movement", KEY_W},
    [KB_LEFT] = {"key.left", "key.categories.movement", KEY_A},
    [KB_BACK] = {"key.back", "key.categories.movement", KEY_S},
    [KB_RIGHT] = {"key.right", "key.categories.movement", KEY_D},
    [KB_JUMP] = {"key.jump", "key.categories.movement", KEY_SPACE},
    [KB_SNEAK] = {"key.sneak", "key.categories.movement", KEY_LSHIFT},
    [KB_SPRINT] = {"key.sprint", "key.categories.movement", KEY_LCONTROL},
    [KB_DROP] = {"key.drop", "key.categories.inventory", KEY_Q},
    [KB_INVENTORY] = {"key.inventory", "key.categories.inventory", KEY_E},
    [KB_CHAT] = {"key.chat", "key.categories.multiplayer", KEY_T},
    [KB_PLAYERLIST] = {"key.playerlist", "key.categories.multiplayer", KEY_TAB},
    [KB_PICK_ITEM] = {"key.pickItem", "key.categories.gameplay", -98},
    [KB_COMMAND] = {"key.command", "key.categories.multiplayer", KEY_SLASH},
    [KB_SCREENSHOT] = {"key.screenshot", "key.categories.misc", KEY_F2},
    [KB_TOGGLE_PERSPECTIVE] = {"key.togglePerspective", "key.categories.misc", KEY_F5},
    [KB_SMOOTH_CAMERA] = {"key.smoothCamera", "key.categories.misc", 0},
    [KB_FULLSCREEN] = {"key.fullscreen", "key.categories.misc", KEY_F11},
    [KB_SPECTATOR_OUTLINES] = {"key.spectatorOutlines", "key.categories.misc", 0},
    [KB_SWAP_HANDS] = {"key.swapHands", "key.categories.inventory", KEY_F},
    [KB_SAVE_TOOLBAR] = {"key.saveToolbarActivator", "key.categories.creative", KEY_C},
    [KB_LOAD_TOOLBAR] = {"key.loadToolbarActivator", "key.categories.creative", KEY_X},
    [KB_ADVANCEMENTS] = {"key.advancements", "key.categories.misc", KEY_L},
    [KB_HOTBAR_1] = {"key.hotbar.1", "key.categories.inventory", KEY_1},
    [KB_HOTBAR_2] = {"key.hotbar.2", "key.categories.inventory", KEY_2},
    [KB_HOTBAR_3] = {"key.hotbar.3", "key.categories.inventory", KEY_3},
    [KB_HOTBAR_4] = {"key.hotbar.4", "key.categories.inventory", KEY_4},
    [KB_HOTBAR_5] = {"key.hotbar.5", "key.categories.inventory", KEY_5},
    [KB_HOTBAR_6] = {"key.hotbar.6", "key.categories.inventory", KEY_6},
    [KB_HOTBAR_7] = {"key.hotbar.7", "key.categories.inventory", KEY_7},
    [KB_HOTBAR_8] = {"key.hotbar.8", "key.categories.inventory", KEY_8},
    [KB_HOTBAR_9] = {"key.hotbar.9", "key.categories.inventory", KEY_9},
};

static const char *const SOUND_CATEGORY_NAMES[10] = {"master", "music", "record", "weather", "block", "hostile", "neutral", "player", "ambient", "voice"};

void options_defaults(Options *o) {
    memset(o, 0, sizeof *o);
    o->mouse_sensitivity = 0.5f;
    o->gamma = 0.0f;
    o->render_distance = 12;
    o->bob_view = 1;
    o->max_fps = 120;
    o->difficulty = 2;
    o->fancy_graphics = 1;
    o->ao = 2;
    o->render_clouds = 2;
    snprintf(o->lang, sizeof o->lang, "en_us");
    o->chat_colors = o->chat_links = o->chat_links_prompt = 1;
    o->chat_opacity = 1.0f;
    o->chat_height_focused = 1.0f;
    o->chat_height_unfocused = 0.44366196f;
    o->chat_scale = 1.0f;
    o->chat_width = 1.0f;
    o->vsync = 1;
    o->pause_on_lost_focus = 1;
    o->held_item_tooltips = 1;
    o->mipmap_levels = 4;
    o->entity_shadows = 1;
    o->main_hand_right = 1;
    o->attack_indicator = 1;
    o->auto_jump = 1;
    for (int i = 0; i < 10; i++) o->sound_volume[i] = 1.0f;
    for (int i = 0; i < KB_COUNT; i++) {
        o->keys[i].name = KEY_DEFAULTS[i].name;
        o->keys[i].category = KEY_DEFAULTS[i].category;
        o->keys[i].default_code = o->keys[i].code = KEY_DEFAULTS[i].code;
    }
}

static int parse_bool(const char *v) { return !strcmp(v, "true"); }

void options_load(Options *o, const char *path) {
    options_defaults(o);
    size_t len;
    char *text = (char *)file_read(path, &len);
    if (!text) return;
    size_t extra_len = 0;
    char *line = text;
    while (line && *line) {
        char *nl = strpbrk(line, "\r\n");
        if (nl) *nl = 0;
        char *colon = strchr(line, ':');
        if (colon) {
            *colon = 0;
            const char *k = line, *v = colon + 1;
            int known = 1;
            /* written verbatim by options_save; without this they would pile up in "extra" on every round trip */
            if (!strcmp(k, "saturation") || !strcmp(k, "anaglyph3d") || !strcmp(k, "fboEnable")) { /* ignored */ }
            else if (!strcmp(k, "invertYMouse")) o->invert_mouse = parse_bool(v);
            else if (!strcmp(k, "mouseSensitivity")) o->mouse_sensitivity = (float)atof(v);
            else if (!strcmp(k, "fov")) o->fov = (float)atof(v);
            else if (!strcmp(k, "gamma")) o->gamma = (float)atof(v);
            else if (!strcmp(k, "renderDistance")) o->render_distance = atoi(v);
            else if (!strcmp(k, "guiScale")) o->gui_scale = atoi(v);
            else if (!strcmp(k, "particles")) o->particles = atoi(v);
            else if (!strcmp(k, "bobView")) o->bob_view = parse_bool(v);
            else if (!strcmp(k, "maxFps")) o->max_fps = atoi(v);
            else if (!strcmp(k, "difficulty")) o->difficulty = atoi(v);
            else if (!strcmp(k, "fancyGraphics")) o->fancy_graphics = parse_bool(v);
            else if (!strcmp(k, "ao")) o->ao = !strcmp(v, "true") ? 2 : !strcmp(v, "false") ? 0 : atoi(v);
            else if (!strcmp(k, "renderClouds")) o->render_clouds = !strcmp(v, "true") ? 2 : !strcmp(v, "fast") ? 1 : 0;
            else if (!strcmp(k, "lang")) snprintf(o->lang, sizeof o->lang, "%s", v);
            else if (!strcmp(k, "chatVisibility")) o->chat_visibility = atoi(v);
            else if (!strcmp(k, "chatColors")) o->chat_colors = parse_bool(v);
            else if (!strcmp(k, "chatLinks")) o->chat_links = parse_bool(v);
            else if (!strcmp(k, "chatLinksPrompt")) o->chat_links_prompt = parse_bool(v);
            else if (!strcmp(k, "chatOpacity")) o->chat_opacity = (float)atof(v);
            else if (!strcmp(k, "chatHeightFocused")) o->chat_height_focused = (float)atof(v);
            else if (!strcmp(k, "chatHeightUnfocused")) o->chat_height_unfocused = (float)atof(v);
            else if (!strcmp(k, "chatScale")) o->chat_scale = (float)atof(v);
            else if (!strcmp(k, "chatWidth")) o->chat_width = (float)atof(v);
            else if (!strcmp(k, "fullscreen")) o->fullscreen = parse_bool(v);
            else if (!strcmp(k, "enableVsync")) o->vsync = parse_bool(v);
            else if (!strcmp(k, "hideServerAddress")) o->hide_server_address = parse_bool(v);
            else if (!strcmp(k, "advancedItemTooltips")) o->advanced_tooltips = parse_bool(v);
            else if (!strcmp(k, "pauseOnLostFocus")) o->pause_on_lost_focus = parse_bool(v);
            else if (!strcmp(k, "heldItemTooltips")) o->held_item_tooltips = parse_bool(v);
            else if (!strcmp(k, "mipmapLevels")) o->mipmap_levels = atoi(v);
            else if (!strcmp(k, "forceUnicodeFont")) o->force_unicode_font = parse_bool(v);
            else if (!strcmp(k, "reducedDebugInfo")) o->reduced_debug_info = parse_bool(v);
            else if (!strcmp(k, "entityShadows")) o->entity_shadows = parse_bool(v);
            else if (!strcmp(k, "mainHand")) o->main_hand_right = strcmp(v, "left") != 0;
            else if (!strcmp(k, "attackIndicator")) o->attack_indicator = atoi(v);
            else if (!strcmp(k, "showSubtitles")) o->show_subtitles = parse_bool(v);
            else if (!strcmp(k, "autoJump")) o->auto_jump = parse_bool(v);
            else if (!strncmp(k, "key_", 4)) {
                known = 0;
                for (int i = 0; i < KB_COUNT; i++)
                    if (!strcmp(k + 4, o->keys[i].name)) { o->keys[i].code = atoi(v); known = 1; }
            } else if (!strncmp(k, "soundCategory_", 14)) {
                known = 0;
                for (int i = 0; i < 10; i++)
                    if (!strcmp(k + 14, SOUND_CATEGORY_NAMES[i])) { o->sound_volume[i] = (float)atof(v); known = 1; }
            } else {
                known = 0;
            }
            if (!known && strcmp(k, "version")) {
                int n = snprintf(o->extra + extra_len, sizeof o->extra - extra_len, "%s:%s\n", k, v);
                if (n > 0 && extra_len + (size_t)n < sizeof o->extra) extra_len += (size_t)n;
            }
        }
        if (!nl) break;
        line = nl + 1;
        while (*line == '\r' || *line == '\n') line++;
    }
    free(text);
    if (o->render_distance < 2) o->render_distance = 2;
    if (o->render_distance > 32) o->render_distance = 32;
}

void options_save(const Options *o, const char *path) {
    FILE *f = fopen(path, "w");
    if (!f) { log_warn("could not save %s", path); return; }
    #define B(x) ((x) ? "true" : "false")
    fprintf(f, "version:1343\ninvertYMouse:%s\nmouseSensitivity:%g\nfov:%g\ngamma:%g\nsaturation:0.0\nrenderDistance:%d\n",
            B(o->invert_mouse), o->mouse_sensitivity, o->fov, o->gamma, o->render_distance);
    fprintf(f, "guiScale:%d\nparticles:%d\nbobView:%s\nanaglyph3d:false\nmaxFps:%d\nfboEnable:true\ndifficulty:%d\n",
            o->gui_scale, o->particles, B(o->bob_view), o->max_fps, o->difficulty);
    fprintf(f, "fancyGraphics:%s\nao:%d\nrenderClouds:%s\nlang:%s\nchatVisibility:%d\nchatColors:%s\nchatLinks:%s\n",
            B(o->fancy_graphics), o->ao, o->render_clouds == 2 ? "true" : o->render_clouds == 1 ? "fast" : "false", o->lang,
            o->chat_visibility, B(o->chat_colors), B(o->chat_links));
    fprintf(f, "chatLinksPrompt:%s\nchatOpacity:%g\nfullscreen:%s\nenableVsync:%s\nadvancedItemTooltips:%s\npauseOnLostFocus:%s\n",
            B(o->chat_links_prompt), o->chat_opacity, B(o->fullscreen), B(o->vsync), B(o->advanced_tooltips), B(o->pause_on_lost_focus));
    fprintf(f, "hideServerAddress:%s\n", B(o->hide_server_address));
    fprintf(f, "heldItemTooltips:%s\nchatHeightFocused:%g\nchatHeightUnfocused:%g\nchatScale:%g\nchatWidth:%g\nmipmapLevels:%d\n",
            B(o->held_item_tooltips), o->chat_height_focused, o->chat_height_unfocused, o->chat_scale, o->chat_width, o->mipmap_levels);
    fprintf(f, "forceUnicodeFont:%s\nreducedDebugInfo:%s\nentityShadows:%s\nmainHand:%s\nattackIndicator:%d\nshowSubtitles:%s\nautoJump:%s\n",
            B(o->force_unicode_font), B(o->reduced_debug_info), B(o->entity_shadows), o->main_hand_right ? "right" : "left",
            o->attack_indicator, B(o->show_subtitles), B(o->auto_jump));
    fputs(o->extra, f);
    for (int i = 0; i < KB_COUNT; i++) fprintf(f, "key_%s:%d\n", o->keys[i].name, o->keys[i].code);
    for (int i = 0; i < 10; i++) fprintf(f, "soundCategory_%s:%g\n", SOUND_CATEGORY_NAMES[i], o->sound_volume[i]);
    #undef B
    fclose(f);
}

float options_fov_degrees(const Options *o) { return 70.0f + o->fov * 40.0f; }

void keys_on_press(Options *o, int code) {
    if (code == 0) return;
    for (int i = 0; i < KB_COUNT; i++) if (o->keys[i].code == code) o->keys[i].press_time++;
}

void keys_set_state(Options *o, int code, int down) {
    if (code == 0) return;
    for (int i = 0; i < KB_COUNT; i++) if (o->keys[i].code == code) o->keys[i].pressed = down;
}

int key_is_pressed(Options *o, KeyBindId k) {
    if (o->keys[k].press_time == 0) return 0;
    o->keys[k].press_time--;
    return 1;
}

int key_is_down(const Options *o, KeyBindId k) { return o->keys[k].pressed; }

void keys_unpress_all(Options *o) {
    for (int i = 0; i < KB_COUNT; i++) { o->keys[i].pressed = 0; o->keys[i].press_time = 0; }
}

const char *key_display_name(int code) {
    static char buf[32];
    if (code < 0) { snprintf(buf, sizeof buf, "Button %d", code + 101); return buf; }
    static const char *const names[256] = {
        [KEY_ESCAPE] = "ESCAPE", [KEY_1] = "1", [KEY_2] = "2", [KEY_3] = "3", [KEY_4] = "4", [KEY_5] = "5", [KEY_6] = "6",
        [KEY_7] = "7", [KEY_8] = "8", [KEY_9] = "9", [KEY_0] = "0", [KEY_MINUS] = "MINUS", [KEY_EQUALS] = "EQUALS",
        [KEY_BACK] = "BACK", [KEY_TAB] = "TAB", [KEY_Q] = "Q", [KEY_W] = "W", [KEY_E] = "E", [KEY_R] = "R", [KEY_T] = "T",
        [KEY_Y] = "Y", [KEY_U] = "U", [KEY_I] = "I", [KEY_O] = "O", [KEY_P] = "P", [KEY_LBRACKET] = "LBRACKET",
        [KEY_RBRACKET] = "RBRACKET", [KEY_RETURN] = "RETURN", [KEY_LCONTROL] = "LCONTROL", [KEY_A] = "A", [KEY_S] = "S",
        [KEY_D] = "D", [KEY_F] = "F", [KEY_G] = "G", [KEY_H] = "H", [KEY_J] = "J", [KEY_K] = "K", [KEY_L] = "L",
        [KEY_SEMICOLON] = "SEMICOLON", [KEY_APOSTROPHE] = "APOSTROPHE", [KEY_GRAVE] = "GRAVE", [KEY_LSHIFT] = "LSHIFT",
        [KEY_BACKSLASH] = "BACKSLASH", [KEY_Z] = "Z", [KEY_X] = "X", [KEY_C] = "C", [KEY_V] = "V", [KEY_B] = "B",
        [KEY_N] = "N", [KEY_M] = "M", [KEY_COMMA] = "COMMA", [KEY_PERIOD] = "PERIOD", [KEY_SLASH] = "SLASH",
        [KEY_RSHIFT] = "RSHIFT", [KEY_MULTIPLY] = "MULTIPLY", [KEY_LMENU] = "LMENU", [KEY_SPACE] = "SPACE",
        [KEY_CAPITAL] = "CAPITAL", [KEY_F1] = "F1", [KEY_F2] = "F2", [KEY_F3] = "F3", [KEY_F4] = "F4", [KEY_F5] = "F5",
        [KEY_F6] = "F6", [KEY_F7] = "F7", [KEY_F8] = "F8", [KEY_F9] = "F9", [KEY_F10] = "F10", [KEY_F11] = "F11",
        [KEY_F12] = "F12", [KEY_RCONTROL] = "RCONTROL", [KEY_RMENU] = "RMENU", [KEY_HOME] = "HOME", [KEY_UP] = "UP",
        [KEY_PRIOR] = "PRIOR", [KEY_LEFT] = "LEFT", [KEY_RIGHT] = "RIGHT", [KEY_END] = "END", [KEY_DOWN] = "DOWN",
        [KEY_NEXT] = "NEXT", [KEY_INSERT] = "INSERT", [KEY_DELETE] = "DELETE",
    };
    if (code == 0) return "NONE";
    if (code < 256 && names[code]) return names[code];
    snprintf(buf, sizeof buf, "#%d", code);
    return buf;
}

int g_options_particles_minimal(void) { return g_options.particles == 2; }
