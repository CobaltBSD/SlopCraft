/* options.c - GameSettings load/save (options.txt, same format as vanilla 1.12.2) and key binding state. */
#include "options.h"
#include "platform.h"
#include "util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdarg.h>

Options g_options;

/* the mods' key bindings (options_key_add): their strings live here, so options_defaults can put them back */
#define MOD_KEYS_MAX (KB_MAX - KB_COUNT)
typedef struct { char name[96], category[96], owner[64]; int code; } ModKey;
static ModKey g_mod_keys[MOD_KEYS_MAX];
static int g_mod_key_count;
static struct { char name[96]; int code; } g_saved_keys[MOD_KEYS_MAX];
static int g_saved_key_count;
static const char *g_mod_categories[MOD_KEYS_MAX];
static int g_mod_category_count;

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
    o->fbo_enable = o->snooper_enabled = o->use_vbo = o->use_native_transport = o->realms_notifications = 1;
    for (int i = 0; i < 7; i++) o->model_parts[i] = 1;   /* setModelParts starts with every part */
    o->tutorial_step = TUTORIAL_MOVEMENT;
    o->memory_profile = 1;   /* balanced */
    for (int i = 0; i < KB_COUNT; i++) {
        o->keys[i].name = KEY_DEFAULTS[i].name;
        o->keys[i].category = KEY_DEFAULTS[i].category;
        o->keys[i].default_code = o->keys[i].code = KEY_DEFAULTS[i].code;
    }
    o->key_count = KB_COUNT;
    for (int i = 0; i < g_mod_key_count; i++) {
        KeyBinding *k = &o->keys[o->key_count++];
        memset(k, 0, sizeof *k);
        k->name = g_mod_keys[i].name;
        k->category = g_mod_keys[i].category;
        k->default_code = k->code = g_mod_keys[i].code;
    }
}

const char *const TUTORIAL_STEP_NAMES[6] = {"movement", "find_tree", "punch_tree", "open_inventory", "craft_planks", "none"};
const char *const MODEL_PART_NAMES[7] = {"cape", "jacket", "left_sleeve", "right_sleeve", "left_pants_leg", "right_pants_leg", "hat"};

static int parse_bool(const char *v) { return !strcmp(v, "true"); }

/* GameSettings.parseFloat: "true" / "false" count as 1 / 0 */
static float parse_float(const char *v) { return !strcmp(v, "true") ? 1.0f : !strcmp(v, "false") ? 0.0f : (float)atof(v); }

/* JsonUtils.gsonDeserialize(GSON, value, List<String>): a JSON array of strings; anything else leaves the list empty */
static void parse_pack_list(const char *v, char (*items)[256], int *count) {
    *count = 0;
    JVal *j = json_parse(v);
    if (j && j->type == J_ARR)
        for (int i = 0; i < j->count && *count < OPT_MAX_PACKS; i++)
            if (j->items[i] && j->items[i]->type == J_STR) snprintf(items[(*count)++], 256, "%s", j->items[i]->str);
    json_free(j);
}

/* [fgmisc] one "key:value" line of options.txt, as GameSettings.loadOptions applies it (also what a Forge mod's
 * change to a GameSettings field arrives as): 1 when the key is one of vanilla's */
int options_set(Options *o, const char *k, const char *v) {
    int known = 1;
    if (!strcmp(k, "mouseSensitivity")) o->mouse_sensitivity = parse_float(v);
    else if (!strcmp(k, "fov")) o->fov = parse_float(v);
    else if (!strcmp(k, "gamma")) o->gamma = parse_float(v);
    else if (!strcmp(k, "saturation")) o->saturation = parse_float(v);
    else if (!strcmp(k, "invertYMouse")) o->invert_mouse = parse_bool(v);
    else if (!strcmp(k, "renderDistance")) o->render_distance = (int)parse_float(v);
    else if (!strcmp(k, "guiScale")) o->gui_scale = (int)parse_float(v);
    else if (!strcmp(k, "particles")) o->particles = (int)parse_float(v);
    else if (!strcmp(k, "bobView")) o->bob_view = parse_bool(v);
    else if (!strcmp(k, "anaglyph3d")) o->anaglyph = parse_bool(v);
    else if (!strcmp(k, "maxFps")) o->max_fps = (int)parse_float(v);
    else if (!strcmp(k, "fboEnable")) o->fbo_enable = parse_bool(v);
    else if (!strcmp(k, "difficulty")) o->difficulty = (int)parse_float(v) & 3;
    else if (!strcmp(k, "fancyGraphics")) o->fancy_graphics = parse_bool(v);
    else if (!strcmp(k, "tutorialStep")) {
        o->tutorial_step = TUTORIAL_NONE;   /* TutorialSteps.getTutorial: unknown names are NONE */
        for (int i = 0; i < 6; i++) if (!strcmp(v, TUTORIAL_STEP_NAMES[i])) o->tutorial_step = i;
    }
    else if (!strcmp(k, "ao")) o->ao = !strcmp(v, "true") ? 2 : !strcmp(v, "false") ? 0 : atoi(v);
    else if (!strcmp(k, "renderClouds")) {
        if (!strcmp(v, "true")) o->render_clouds = 2;
        else if (!strcmp(v, "false")) o->render_clouds = 0;
        else if (!strcmp(v, "fast")) o->render_clouds = 1;
    }
    else if (!strcmp(k, "attackIndicator")) {
        if (!strcmp(v, "0")) o->attack_indicator = 0;
        else if (!strcmp(v, "1")) o->attack_indicator = 1;
        else if (!strcmp(v, "2")) o->attack_indicator = 2;
    }
    else if (!strcmp(k, "resourcePacks")) parse_pack_list(v, o->resource_packs, &o->resource_pack_count);
    else if (!strcmp(k, "incompatibleResourcePacks")) parse_pack_list(v, o->incompatible_packs, &o->incompatible_pack_count);
    else if (!strcmp(k, "lastServer")) snprintf(o->last_server, sizeof o->last_server, "%s", v);
    else if (!strcmp(k, "lang")) snprintf(o->lang, sizeof o->lang, "%s", v);
    else if (!strcmp(k, "chatVisibility")) o->chat_visibility = atoi(v) >= 0 && atoi(v) <= 2 ? atoi(v) : 0;
    else if (!strcmp(k, "chatColors")) o->chat_colors = parse_bool(v);
    else if (!strcmp(k, "chatLinks")) o->chat_links = parse_bool(v);
    else if (!strcmp(k, "chatLinksPrompt")) o->chat_links_prompt = parse_bool(v);
    else if (!strcmp(k, "chatOpacity")) o->chat_opacity = parse_float(v);
    else if (!strcmp(k, "snooperEnabled")) o->snooper_enabled = parse_bool(v);
    else if (!strcmp(k, "fullscreen")) o->fullscreen = parse_bool(v);
    else if (!strcmp(k, "enableVsync")) o->vsync = parse_bool(v);
    else if (!strcmp(k, "useVbo")) o->use_vbo = parse_bool(v);
    else if (!strcmp(k, "hideServerAddress")) o->hide_server_address = parse_bool(v);
    else if (!strcmp(k, "advancedItemTooltips")) o->advanced_tooltips = parse_bool(v);
    else if (!strcmp(k, "pauseOnLostFocus")) o->pause_on_lost_focus = parse_bool(v);
    else if (!strcmp(k, "touchscreen")) o->touchscreen = parse_bool(v);
    else if (!strcmp(k, "overrideHeight")) o->override_height = atoi(v);
    else if (!strcmp(k, "overrideWidth")) o->override_width = atoi(v);
    else if (!strcmp(k, "heldItemTooltips")) o->held_item_tooltips = parse_bool(v);
    else if (!strcmp(k, "chatHeightFocused")) o->chat_height_focused = parse_float(v);
    else if (!strcmp(k, "chatHeightUnfocused")) o->chat_height_unfocused = parse_float(v);
    else if (!strcmp(k, "chatScale")) o->chat_scale = parse_float(v);
    else if (!strcmp(k, "chatWidth")) o->chat_width = parse_float(v);
    else if (!strcmp(k, "mipmapLevels")) o->mipmap_levels = atoi(v);
    else if (!strcmp(k, "forceUnicodeFont")) o->force_unicode_font = parse_bool(v);
    else if (!strcmp(k, "reducedDebugInfo")) o->reduced_debug_info = parse_bool(v);
    else if (!strcmp(k, "useNativeTransport")) o->use_native_transport = parse_bool(v);
    else if (!strcmp(k, "entityShadows")) o->entity_shadows = parse_bool(v);
    else if (!strcmp(k, "mainHand")) o->main_hand_right = strcmp(v, "left") != 0;
    else if (!strcmp(k, "showSubtitles")) o->show_subtitles = parse_bool(v);
    else if (!strcmp(k, "realmsNotifications")) o->realms_notifications = parse_bool(v);
    else if (!strcmp(k, "enableWeakAttacks")) o->enable_weak_attacks = parse_bool(v);
    else if (!strcmp(k, "autoJump")) o->auto_jump = parse_bool(v);
    else if (!strcmp(k, "narrator")) o->narrator = atoi(v);
    else if (!strcmp(k, "slopcraftMemoryProfile")) {   /* SlopCraft's own line (memprofile.h), not vanilla's */
        o->memory_profile = !strcmp(v, "low") ? 0 : !strcmp(v, "high") ? 2 : 1;
        known = 0;
    }
    else if (!strncmp(k, "key_", 4)) {
        int found = 0;
        for (int i = 0; i < o->key_count; i++)
            if (!strcmp(k + 4, o->keys[i].name)) { o->keys[i].code = atoi(v); found = 1; }
        /* a mod's binding, before the mod has registered it: kept for options_key_add */
        if (!found && g_saved_key_count < MOD_KEYS_MAX) {
            snprintf(g_saved_keys[g_saved_key_count].name, sizeof g_saved_keys[0].name, "%s", k + 4);
            g_saved_keys[g_saved_key_count++].code = atoi(v);
        }
    } else if (!strncmp(k, "soundCategory_", 14)) {
        for (int i = 0; i < 10; i++)
            if (!strcmp(k + 14, SOUND_CATEGORY_NAMES[i])) o->sound_volume[i] = parse_float(v);
    } else if (!strncmp(k, "modelPart_", 10)) {
        for (int i = 0; i < 7; i++)
            if (!strcmp(k + 10, MODEL_PART_NAMES[i])) o->model_parts[i] = parse_bool(v);
    }
    else known = 0;
    return known;
}

void options_load(Options *o, const char *path) {
    options_defaults(o);
    size_t len;
    char *text = (char *)file_read(path, &len);
    if (!text) return;
    char *line = text;
    /* GameSettings.loadOptions: every "key:value" line (split at the first colon) is applied; unknown keys are dropped
     * and not written back by saveOptions */
    while (line && *line) {
        char *nl = strpbrk(line, "\r\n");
        if (nl) *nl = 0;
        char *colon = strchr(line, ':');
        if (colon) {
            *colon = 0;
            const char *k = line, *v = colon + 1;
            options_set(o, k, v);
        }
        if (!nl) break;
        line = nl + 1;
        while (*line == '\r' || *line == '\n') line++;
    }
    free(text);
    if (o->render_distance < 2) o->render_distance = 2;
    /* what the file asked for, up to the most a mod can raise the maximum to (options_set_view_max), then held to
     * the maximum in force - vanilla's 32 until a mod has said otherwise */
    g_view_wanted = o->render_distance > OPT_VIEW_MAX_LIMIT ? OPT_VIEW_MAX_LIMIT : o->render_distance;
    if (o->render_distance > g_view_max) o->render_distance = g_view_max;
}

/* options.h: the render distance's maximum (sc.view.set_max_distance, mod_lua_view.c) */
int g_view_max = OPT_VIEW_VANILLA_MAX;
int g_view_wanted;
int g_view_sim = OPT_VIEW_VANILLA_MAX;
volatile int g_view_pending;

int options_set_view_distance(Options *o, int n) {
    if (n < 2) n = 2;
    if (n > g_view_max) n = g_view_max;
    g_view_wanted = 0;          /* a distance chosen now replaces what options.txt asked for */
    if (n == o->render_distance) return 0;
    o->render_distance = n;
    g_view_pending = 1;
    return 1;
}

int options_set_view_max(Options *o, int n) {
    if (n < OPT_VIEW_VANILLA_MAX) n = OPT_VIEW_VANILLA_MAX;
    if (n > OPT_VIEW_MAX_LIMIT) n = OPT_VIEW_MAX_LIMIT;
    int old = o->render_distance;
    g_view_max = n;
    /* the distance options.txt asked for, the first time a maximum lets it in: a game started with a mod that raises
     * the maximum comes back at the distance it was left at, not at 32 (the file is read before the mods load) */
    if (g_view_wanted > o->render_distance) {
        o->render_distance = g_view_wanted < n ? g_view_wanted : n;
        if (o->render_distance == g_view_wanted) g_view_wanted = 0;
    }
    if (o->render_distance > n) o->render_distance = n;
    if (o->render_distance != old) g_view_pending = 1;
    return o->render_distance != old;
}

/* Float.toString: the shortest decimal that reads back as the same float, "1.0" style between 1e-3 and 1e7, else
 * computerized scientific notation ("1.0E-4") */
void options_java_float(float f, char *out, int n) {
    if (f != f) { snprintf(out, (size_t)n, "NaN"); return; }
    if (f == 0.0f) { snprintf(out, (size_t)n, "%s", signbit(f) ? "-0.0" : "0.0"); return; }
    char buf[48];
    for (int p = 1; p <= 9; p++) {
        snprintf(buf, sizeof buf, "%.*e", p - 1, (double)f);
        if ((float)strtod(buf, NULL) == f) break;
    }
    /* buf: [-]d.ddde[+-]xx */
    int neg = buf[0] == '-';
    char digits[16];
    int nd = 0;
    const char *e = buf + neg;
    for (; *e && *e != 'e'; e++) if (*e >= '0' && *e <= '9' && nd < 15) digits[nd++] = *e;
    while (nd > 1 && digits[nd - 1] == '0') nd--;
    digits[nd] = 0;
    int exp10 = *e ? atoi(e + 1) : 0;
    char res[64];
    int k = 0;
    if (neg) res[k++] = '-';
    double a = fabs((double)f);
    if (a >= 1e-3 && a < 1e7) {
        if (exp10 >= 0) {
            for (int i = 0; i <= exp10; i++) res[k++] = i < nd ? digits[i] : '0';
            res[k++] = '.';
            if (nd > exp10 + 1) for (int i = exp10 + 1; i < nd; i++) res[k++] = digits[i];
            else res[k++] = '0';
        } else {
            res[k++] = '0';
            res[k++] = '.';
            for (int i = 0; i < -exp10 - 1; i++) res[k++] = '0';
            for (int i = 0; i < nd; i++) res[k++] = digits[i];
        }
        res[k] = 0;
    } else {
        res[k++] = digits[0];
        res[k++] = '.';
        if (nd > 1) for (int i = 1; i < nd; i++) res[k++] = digits[i];
        else res[k++] = '0';
        res[k] = 0;
        snprintf(res + k, sizeof res - (size_t)k, "E%d", exp10);
    }
    snprintf(out, (size_t)n, "%s", res);
}

/* Gson.toJson(List<String>): HTML-safe escaping of < > & = ' plus the JSON escapes */
void options_json_list(char (*items)[256], int count, char *out, int n) {
    int k = 0;
    #define PUT(c) do { if (k < n - 1) out[k++] = (c); } while (0)
    PUT('[');
    for (int i = 0; i < count; i++) {
        if (i) PUT(',');
        PUT('"');
        for (const unsigned char *s = (const unsigned char *)items[i]; *s; s++) {
            char esc[8];
            const char *rep = NULL;
            switch (*s) {
            case '"': rep = "\\\""; break;
            case '\\': rep = "\\\\"; break;
            case '\t': rep = "\\t"; break;
            case '\b': rep = "\\b"; break;
            case '\n': rep = "\\n"; break;
            case '\r': rep = "\\r"; break;
            case '\f': rep = "\\f"; break;
            case '<': case '>': case '&': case '=': case '\'':
                snprintf(esc, sizeof esc, "\\u%04x", *s);
                rep = esc;
                break;
            default:
                if (*s < 0x20) {
                    snprintf(esc, sizeof esc, "\\u%04x", *s);
                    rep = esc;
                } else if (s[0] == 0xE2 && s[1] == 0x80 && (s[2] == 0xA8 || s[2] == 0xA9)) {   /* U+2028 / U+2029 */
                    snprintf(esc, sizeof esc, "\\u%04x", s[2] == 0xA8 ? 0x2028 : 0x2029);
                    rep = esc;
                    s += 2;
                }
                break;
            }
            if (rep) for (; *rep; rep++) PUT(*rep);
            else PUT((char)*s);
        }
        PUT('"');
    }
    PUT(']');
    out[k] = 0;
    #undef PUT
}

/* GameSettings.saveOptions: every field in vanilla's order */
/* [fgmisc] saveOptions' lines into a growing buffer */
typedef struct { char *s; size_t len, cap; } OptText;
static void ot_printf(OptText *t, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (t->len + (size_t)n + 1 > t->cap) {
        while (t->len + (size_t)n + 1 > t->cap) t->cap = t->cap ? t->cap * 2 : 4096;
        t->s = xrealloc(t->s, t->cap);
    }
    va_start(ap, fmt);
    vsnprintf(t->s + t->len, t->cap - t->len, fmt, ap);
    va_end(ap);
    t->len += (size_t)n;
}

/* GameSettings.saveOptions: every field in vanilla's order, as the text options.txt holds (malloc'd) */
char *options_text(const Options *o) {
    OptText t = {0};
    OptText *f = &t;
    ot_printf(f, "%s", "");
    #define B(x) ((x) ? "true" : "false")
    char f1[32], f2[32], f3[32], f4[32];
    static char list[OPT_MAX_PACKS * 300];
    options_java_float(o->mouse_sensitivity, f1, sizeof f1);
    options_java_float(o->fov, f2, sizeof f2);
    options_java_float(o->gamma, f3, sizeof f3);
    options_java_float(o->saturation, f4, sizeof f4);
    ot_printf(f, "version:1343\ninvertYMouse:%s\nmouseSensitivity:%s\nfov:%s\ngamma:%s\nsaturation:%s\nrenderDistance:%d\n",
            B(o->invert_mouse), f1, f2, f3, f4, o->render_distance);
    ot_printf(f, "guiScale:%d\nparticles:%d\nbobView:%s\nanaglyph3d:%s\nmaxFps:%d\nfboEnable:%s\ndifficulty:%d\n",
            o->gui_scale, o->particles, B(o->bob_view), B(o->anaglyph), o->max_fps, B(o->fbo_enable), o->difficulty);
    ot_printf(f, "fancyGraphics:%s\nao:%d\nrenderClouds:%s\n", B(o->fancy_graphics), o->ao,
            o->render_clouds == 2 ? "true" : o->render_clouds == 1 ? "fast" : "false");
    options_json_list((char (*)[256])o->resource_packs, o->resource_pack_count, list, (int)sizeof list);
    ot_printf(f, "resourcePacks:%s\n", list);
    options_json_list((char (*)[256])o->incompatible_packs, o->incompatible_pack_count, list, (int)sizeof list);
    ot_printf(f, "incompatibleResourcePacks:%s\n", list);
    options_java_float(o->chat_opacity, f1, sizeof f1);
    ot_printf(f, "lastServer:%s\nlang:%s\nchatVisibility:%d\nchatColors:%s\nchatLinks:%s\nchatLinksPrompt:%s\nchatOpacity:%s\n",
            o->last_server, o->lang, o->chat_visibility, B(o->chat_colors), B(o->chat_links), B(o->chat_links_prompt), f1);
    ot_printf(f, "snooperEnabled:%s\nfullscreen:%s\nenableVsync:%s\nuseVbo:%s\nhideServerAddress:%s\nadvancedItemTooltips:%s\n",
            B(o->snooper_enabled), B(o->fullscreen), B(o->vsync), B(o->use_vbo), B(o->hide_server_address), B(o->advanced_tooltips));
    ot_printf(f, "pauseOnLostFocus:%s\ntouchscreen:%s\noverrideWidth:%d\noverrideHeight:%d\nheldItemTooltips:%s\n",
            B(o->pause_on_lost_focus), B(o->touchscreen), o->override_width, o->override_height, B(o->held_item_tooltips));
    options_java_float(o->chat_height_focused, f1, sizeof f1);
    options_java_float(o->chat_height_unfocused, f2, sizeof f2);
    options_java_float(o->chat_scale, f3, sizeof f3);
    options_java_float(o->chat_width, f4, sizeof f4);
    ot_printf(f, "chatHeightFocused:%s\nchatHeightUnfocused:%s\nchatScale:%s\nchatWidth:%s\nmipmapLevels:%d\n", f1, f2, f3, f4,
            o->mipmap_levels);
    ot_printf(f, "forceUnicodeFont:%s\nreducedDebugInfo:%s\nuseNativeTransport:%s\nentityShadows:%s\nmainHand:%s\n",
            B(o->force_unicode_font), B(o->reduced_debug_info), B(o->use_native_transport), B(o->entity_shadows),
            o->main_hand_right ? "right" : "left");
    ot_printf(f, "attackIndicator:%d\nshowSubtitles:%s\nrealmsNotifications:%s\nenableWeakAttacks:%s\nautoJump:%s\n",
            o->attack_indicator, B(o->show_subtitles), B(o->realms_notifications), B(o->enable_weak_attacks), B(o->auto_jump));
    ot_printf(f, "narrator:%d\ntutorialStep:%s\n", o->narrator,
            TUTORIAL_STEP_NAMES[o->tutorial_step >= 0 && o->tutorial_step < 6 ? o->tutorial_step : TUTORIAL_NONE]);
    for (int i = 0; i < o->key_count; i++) ot_printf(f, "key_%s:%d\n", o->keys[i].name, o->keys[i].code);
    for (int i = 0; i < 10; i++) {
        options_java_float(o->sound_volume[i], f1, sizeof f1);
        ot_printf(f, "soundCategory_%s:%s\n", SOUND_CATEGORY_NAMES[i], f1);
    }
    for (int i = 0; i < 7; i++) ot_printf(f, "modelPart_%s:%s\n", MODEL_PART_NAMES[i], B(o->model_parts[i]));
    /* SlopCraft's memory profile, after everything vanilla writes and only when it was chosen: a file the player
     * never changed it in stays line for line what vanilla's saveOptions produces */
    if (o->memory_profile == 0 || o->memory_profile == 2)
        ot_printf(f, "slopcraftMemoryProfile:%s\n", o->memory_profile == 0 ? "low" : "high");
    #undef B
    return t.s;
}

void options_save(const Options *o, const char *path) {
    FILE *f = fopen(path, "w");
    if (!f) { log_warn("could not save %s", path); return; }
    char *text = options_text(o);
    if (text) fputs(text, f);
    free(text);
    fclose(f);
}

float options_fov_degrees(const Options *o) { return 70.0f + o->fov * 40.0f; }

int g_keys_forge;
int g_keys_in_gui;

/* GameSettings' fields in declaration order: the order its constructor puts them into KeyBinding.KEYBIND_ARRAY */
static const unsigned char KEYBIND_CTOR_ORDER[KB_COUNT] = {
    KB_FORWARD, KB_LEFT, KB_BACK, KB_RIGHT, KB_JUMP, KB_SNEAK, KB_SPRINT, KB_INVENTORY, KB_SWAP_HANDS, KB_DROP, KB_USE,
    KB_ATTACK, KB_PICK_ITEM, KB_CHAT, KB_PLAYERLIST, KB_COMMAND, KB_SCREENSHOT, KB_TOGGLE_PERSPECTIVE, KB_SMOOTH_CAMERA,
    KB_FULLSCREEN, KB_SPECTATOR_OUTLINES, KB_ADVANCEMENTS, KB_HOTBAR_1, KB_HOTBAR_2, KB_HOTBAR_3, KB_HOTBAR_4,
    KB_HOTBAR_5, KB_HOTBAR_6, KB_HOTBAR_7, KB_HOTBAR_8, KB_HOTBAR_9, KB_SAVE_TOOLBAR, KB_LOAD_TOOLBAR,
};

/* Forge's GameSettings.setForgeKeybindProperties: these are KeyConflictContext.IN_GAME, the rest UNIVERSAL */
static int key_in_game_context(int i) {
    switch (i) {
    case KB_FORWARD: case KB_LEFT: case KB_BACK: case KB_RIGHT: case KB_JUMP: case KB_SNEAK: case KB_SPRINT:
    case KB_ATTACK: case KB_CHAT: case KB_PLAYERLIST: case KB_COMMAND: case KB_TOGGLE_PERSPECTIVE:
    case KB_SMOOTH_CAMERA: case KB_SWAP_HANDS: return 1;
    default: return 0;
    }
}

/* KEYBIND_ARRAY.values(): a java.util.HashMap<String, KeyBinding> - by bucket of the description's String.hashCode
 * (spread h ^ h >>> 16, table grown from 16 at a 0.75 load), and in insertion order within a bucket */
static int keybind_array_order(const Options *o, int *out) {
    int n = 0;
    uint32_t bucket[KB_MAX];
    for (int i = 0; i < KB_COUNT && i < o->key_count; i++) out[n++] = KEYBIND_CTOR_ORDER[i];
    for (int i = KB_COUNT; i < o->key_count; i++) out[n++] = i;   /* the mods', as they were made */
    uint32_t cap = 16;
    while ((uint32_t)n > cap / 4 * 3) cap *= 2;
    for (int k = 0; k < n; k++) {
        uint32_t h = 0;
        for (const char *s = o->keys[out[k]].name; s && *s; s++) h = h * 31u + (uint8_t)*s;
        bucket[k] = (h ^ h >> 16) & (cap - 1);
    }
    for (int k = 1; k < n; k++) {   /* stable: insertion order within a bucket */
        int v = out[k];
        uint32_t b = bucket[k];
        int j = k - 1;
        while (j >= 0 && bucket[j] > b) { out[j + 1] = out[j]; bucket[j + 1] = bucket[j]; j--; }
        out[j + 1] = v;
        bucket[j + 1] = b;
    }
    return n;
}

int keys_press_target(const Options *o, int code) {
    if (code == 0) return -1;
    int order[KB_MAX], n = keybind_array_order(o, order), hit = -1;
    for (int k = 0; k < n; k++) {
        int i = order[k];
        if (o->keys[i].code != code) continue;
        if (!g_keys_forge) { hit = i; continue; }   /* IntHashMap.addKey: the last one put stays */
        if (i < KB_COUNT && key_in_game_context(i) && g_keys_in_gui) continue;   /* KeyConflictContext.IN_GAME */
        return i;                                   /* KeyBindingMap.lookupActive: the first active one */
    }
    return hit;
}

void keys_on_press(Options *o, int code) {
    int i = keys_press_target(o, code);
    if (i >= 0) o->keys[i].press_time++;
}

void keys_set_state(Options *o, int code, int down) {
    if (code == 0) return;
    if (g_keys_forge) {   /* KeyBindingMap.lookupAll: every binding of the key */
        for (int i = 0; i < o->key_count; i++) if (o->keys[i].code == code) o->keys[i].pressed = down;
        return;
    }
    int i = keys_press_target(o, code);   /* IntHashMap.lookup: the one binding of the key */
    if (i >= 0) o->keys[i].pressed = down;
}

int key_is_pressed(Options *o, KeyBindId k) {
    if (o->keys[k].press_time == 0) return 0;
    o->keys[k].press_time--;
    return 1;
}

int key_is_down(const Options *o, KeyBindId k) { return o->keys[k].pressed; }

void keys_unpress_all(Options *o) {
    for (int i = 0; i < o->key_count; i++) { o->keys[i].pressed = 0; o->keys[i].press_time = 0; }
}

int options_key_add(Options *o, const char *name, const char *category, int default_code, const char *owner) {
    ModKey *m;
    KeyBinding *k;
    const char *clash = NULL;
    int clash_index = -1;
    if (!name || !*name) return -1;
    if (!owner || !*owner) owner = "a mod";
    for (int i = 0; i < o->key_count; i++) {
        if (strcmp(o->keys[i].name, name)) continue;
        /* a mod's binding is named with its ModKey's own string; any other is vanilla's */
        const char *had = "minecraft";
        for (int j = 0; j < g_mod_key_count; j++) if (o->keys[i].name == g_mod_keys[j].name) { had = g_mod_keys[j].owner; break; }
        if (!strcmp(had, owner)) return i;
        if (!clash) { clash = had; clash_index = i; }
    }
    if (g_mod_key_count == MOD_KEYS_MAX || o->key_count == KB_MAX) return -1;
    if (clash)
        log_warn("key binding \"%s\" of %s: %s has one of that name already (handle %d); this one is a binding of its own "
                 "(handle %d), and the two share their line in options.txt", name, owner, clash, clash_index, o->key_count);
    g_keys_forge = 1;   /* a mod's binding: the keys follow Forge's KeyBindingMap from now on */
    m = &g_mod_keys[g_mod_key_count++];
    snprintf(m->name, sizeof m->name, "%s", name);
    snprintf(m->owner, sizeof m->owner, "%s", owner);
    snprintf(m->category, sizeof m->category, "%s", category && *category ? category : "key.categories.misc");
    m->code = default_code;
    k = &o->keys[o->key_count];
    memset(k, 0, sizeof *k);
    k->name = m->name;
    k->category = m->category;
    k->default_code = k->code = default_code;
    for (int i = 0; i < g_saved_key_count; i++) if (!strcmp(g_saved_keys[i].name, name)) k->code = g_saved_keys[i].code;
    if (options_key_category_order(m->category) == 0 && g_mod_category_count < MOD_KEYS_MAX)
        g_mod_categories[g_mod_category_count++] = m->category;
    return o->key_count++;
}

int options_key_category_order(const char *c) {
    static const char *const ORDER[] = {"key.categories.movement", "key.categories.gameplay", "key.categories.inventory",
                                        "key.categories.creative", "key.categories.multiplayer", "key.categories.ui", "key.categories.misc"};
    if (!c) return 0;
    for (int i = 0; i < 7; i++) if (!strcmp(c, ORDER[i])) return i + 1;
    for (int i = 0; i < g_mod_category_count; i++) if (!strcmp(c, g_mod_categories[i])) return 8 + i;
    return 0;
}

/* I18n for the mouse button names; set by the GUI (gui.c), NULL shows the keys */
const char *(*options_translate)(const char *key);

/* GameSettings.getKeyDisplayString: mouse buttons translated, keyboard codes by LWJGL's Keyboard.getKeyName (the
 * KEY_* field names without "KEY_", the deprecated *WIN aliases skipped), typed characters (code - 256) upper-cased.
 * A code LWJGL has no name for gives null, which the buttons draw as nothing. */
const char *key_display_name(int code) {
    static char buf[64];
    if (code < 0) {
        const char *key = code == -100 ? "key.mouse.left" : code == -99 ? "key.mouse.right" : code == -98 ? "key.mouse.middle" : NULL;
        const char *t = key && options_translate ? options_translate(key) : key;
        if (t) return t;
        const char *fmt = options_translate ? options_translate("key.mouseButton") : "Button %1$s";
        char num[16];
        snprintf(num, sizeof num, "%d", code + 101);
        const char *at = strstr(fmt, "%1$s");
        size_t skip = 4;
        if (!at) { at = strstr(fmt, "%s"); skip = 2; }
        if (at) snprintf(buf, sizeof buf, "%.*s%s%s", (int)(at - fmt), fmt, num, at + skip);
        else snprintf(buf, sizeof buf, "%s", fmt);
        return buf;
    }
    static const char *const names[256] = {
        [0x00] = "NONE", [0x01] = "ESCAPE", [0x02] = "1", [0x03] = "2", [0x04] = "3", [0x05] = "4", [0x06] = "5",
        [0x07] = "6", [0x08] = "7", [0x09] = "8", [0x0A] = "9", [0x0B] = "0", [0x0C] = "MINUS", [0x0D] = "EQUALS",
        [0x0E] = "BACK", [0x0F] = "TAB", [0x10] = "Q", [0x11] = "W", [0x12] = "E", [0x13] = "R", [0x14] = "T",
        [0x15] = "Y", [0x16] = "U", [0x17] = "I", [0x18] = "O", [0x19] = "P", [0x1A] = "LBRACKET", [0x1B] = "RBRACKET",
        [0x1C] = "RETURN", [0x1D] = "LCONTROL", [0x1E] = "A", [0x1F] = "S", [0x20] = "D", [0x21] = "F", [0x22] = "G",
        [0x23] = "H", [0x24] = "J", [0x25] = "K", [0x26] = "L", [0x27] = "SEMICOLON", [0x28] = "APOSTROPHE",
        [0x29] = "GRAVE", [0x2A] = "LSHIFT", [0x2B] = "BACKSLASH", [0x2C] = "Z", [0x2D] = "X", [0x2E] = "C",
        [0x2F] = "V", [0x30] = "B", [0x31] = "N", [0x32] = "M", [0x33] = "COMMA", [0x34] = "PERIOD", [0x35] = "SLASH",
        [0x36] = "RSHIFT", [0x37] = "MULTIPLY", [0x38] = "LMENU", [0x39] = "SPACE", [0x3A] = "CAPITAL",
        [0x3B] = "F1", [0x3C] = "F2", [0x3D] = "F3", [0x3E] = "F4", [0x3F] = "F5", [0x40] = "F6", [0x41] = "F7",
        [0x42] = "F8", [0x43] = "F9", [0x44] = "F10", [0x45] = "NUMLOCK", [0x46] = "SCROLL", [0x47] = "NUMPAD7",
        [0x48] = "NUMPAD8", [0x49] = "NUMPAD9", [0x4A] = "SUBTRACT", [0x4B] = "NUMPAD4", [0x4C] = "NUMPAD5",
        [0x4D] = "NUMPAD6", [0x4E] = "ADD", [0x4F] = "NUMPAD1", [0x50] = "NUMPAD2", [0x51] = "NUMPAD3",
        [0x52] = "NUMPAD0", [0x53] = "DECIMAL", [0x57] = "F11", [0x58] = "F12", [0x64] = "F13", [0x65] = "F14",
        [0x66] = "F15", [0x67] = "F16", [0x68] = "F17", [0x69] = "F18", [0x70] = "KANA", [0x71] = "F19",
        [0x79] = "CONVERT", [0x7B] = "NOCONVERT", [0x7D] = "YEN", [0x8D] = "NUMPADEQUALS", [0x90] = "CIRCUMFLEX",
        [0x91] = "AT", [0x92] = "COLON", [0x93] = "UNDERLINE", [0x94] = "KANJI", [0x95] = "STOP", [0x96] = "AX",
        [0x97] = "UNLABELED", [0x9C] = "NUMPADENTER", [0x9D] = "RCONTROL", [0xA7] = "SECTION", [0xB3] = "NUMPADCOMMA",
        [0xB5] = "DIVIDE", [0xB7] = "SYSRQ", [0xB8] = "RMENU", [0xC4] = "FUNCTION", [0xC5] = "PAUSE", [0xC7] = "HOME",
        [0xC8] = "UP", [0xC9] = "PRIOR", [0xCB] = "LEFT", [0xCD] = "RIGHT", [0xCF] = "END", [0xD0] = "DOWN",
        [0xD1] = "NEXT", [0xD2] = "INSERT", [0xD3] = "DELETE", [0xDA] = "CLEAR", [0xDB] = "LMETA", [0xDC] = "RMETA",
        [0xDD] = "APPS", [0xDE] = "POWER", [0xDF] = "SLEEP",
    };
    if (code < 256) return names[code] ? names[code] : "";
    /* String.format("%c", (char)(code - 256)).toUpperCase() (ASCII case mapping; other characters as they are) */
    uint32_t c = (uint32_t)(code - 256) & 0xFFFF;
    if (c >= 'a' && c <= 'z') c -= 32;
    if (c < 0x80) snprintf(buf, sizeof buf, "%c", (char)c);
    else if (c < 0x800) snprintf(buf, sizeof buf, "%c%c", (char)(0xC0 | c >> 6), (char)(0x80 | (c & 63)));
    else snprintf(buf, sizeof buf, "%c%c%c", (char)(0xE0 | c >> 12), (char)(0x80 | (c >> 6 & 63)), (char)(0x80 | (c & 63)));
    return buf;
}
