/* gui_options.c - GuiOptions, GuiVideoSettings (+GuiOptionsRowList), GuiControls (+GuiKeyBindingList),
 * GuiScreenOptionsSounds, and GameSettings.Options value/label logic. */
#include "gui_screens.h"
#include "render.h"
#include "model.h"
#include "textures.h"
#include "assets.h"
#include "net.h"
#include "server.h"
#include "ultrafps.h"
#include <stdlib.h>
#include <string.h>

extern int g_leaves_fancy;

#define STR_ESCAPE "\xC2\xA7"

/* ================================================================== GameSettings.Options */
enum {
    OPT_INVERT_MOUSE, OPT_SENSITIVITY, OPT_FOV, OPT_GAMMA, OPT_SATURATION, OPT_RENDER_DISTANCE, OPT_VIEW_BOBBING, OPT_ANAGLYPH,
    OPT_FRAMERATE_LIMIT, OPT_FBO_ENABLE, OPT_RENDER_CLOUDS, OPT_GRAPHICS, OPT_AMBIENT_OCCLUSION, OPT_GUI_SCALE, OPT_PARTICLES,
    OPT_CHAT_VISIBILITY, OPT_CHAT_COLOR, OPT_CHAT_LINKS, OPT_CHAT_OPACITY, OPT_CHAT_LINKS_PROMPT, OPT_SNOOPER_ENABLED,
    OPT_USE_FULLSCREEN, OPT_ENABLE_VSYNC, OPT_USE_VBO, OPT_TOUCHSCREEN, OPT_CHAT_SCALE, OPT_CHAT_WIDTH, OPT_CHAT_HEIGHT_FOCUSED,
    OPT_CHAT_HEIGHT_UNFOCUSED, OPT_MIPMAP_LEVELS, OPT_FORCE_UNICODE_FONT, OPT_REDUCED_DEBUG_INFO, OPT_ENTITY_SHADOWS,
    OPT_MAIN_HAND, OPT_ATTACK_INDICATOR, OPT_ENABLE_WEAK_ATTACKS, OPT_SHOW_SUBTITLES, OPT_REALMS_NOTIFICATIONS, OPT_AUTO_JUMP,
    OPT_NARRATOR, OPT_COUNT
};

typedef struct { const char *key; int is_float, is_bool; float min, max, step; } OptDef;
static const OptDef OPTS[OPT_COUNT] = {
    [OPT_INVERT_MOUSE] = {"options.invertMouse", 0, 1, 0, 1, 0},
    [OPT_SENSITIVITY] = {"options.sensitivity", 1, 0, 0, 1, 0},
    [OPT_FOV] = {"options.fov", 1, 0, 30, 110, 1},
    [OPT_GAMMA] = {"options.gamma", 1, 0, 0, 1, 0},
    [OPT_SATURATION] = {"options.saturation", 1, 0, 0, 1, 0},
    [OPT_RENDER_DISTANCE] = {"options.renderDistance", 1, 0, 2, 32, 1},   /* valueMax raised to 32 on 64-bit JVMs */
    [OPT_VIEW_BOBBING] = {"options.viewBobbing", 0, 1, 0, 1, 0},
    [OPT_ANAGLYPH] = {"options.anaglyph", 0, 1, 0, 1, 0},
    [OPT_FRAMERATE_LIMIT] = {"options.framerateLimit", 1, 0, 10, 260, 10},
    [OPT_FBO_ENABLE] = {"options.fboEnable", 0, 1, 0, 1, 0},
    [OPT_RENDER_CLOUDS] = {"options.renderClouds", 0, 0, 0, 1, 0},
    [OPT_GRAPHICS] = {"options.graphics", 0, 0, 0, 1, 0},
    [OPT_AMBIENT_OCCLUSION] = {"options.ao", 0, 0, 0, 1, 0},
    [OPT_GUI_SCALE] = {"options.guiScale", 0, 0, 0, 1, 0},
    [OPT_PARTICLES] = {"options.particles", 0, 0, 0, 1, 0},
    [OPT_USE_FULLSCREEN] = {"options.fullscreen", 0, 1, 0, 1, 0},
    [OPT_ENABLE_VSYNC] = {"options.vsync", 0, 1, 0, 1, 0},
    [OPT_USE_VBO] = {"options.vbo", 0, 1, 0, 1, 0},
    [OPT_TOUCHSCREEN] = {"options.touchscreen", 0, 1, 0, 1, 0},
    [OPT_SNOOPER_ENABLED] = {"options.snooper", 0, 1, 0, 1, 0},
    [OPT_MIPMAP_LEVELS] = {"options.mipmapLevels", 1, 0, 0, 4, 1},
    [OPT_ENTITY_SHADOWS] = {"options.entityShadows", 0, 1, 0, 1, 0},
    [OPT_CHAT_VISIBILITY] = {"options.chat.visibility", 0, 0, 0, 1, 0},
    [OPT_CHAT_COLOR] = {"options.chat.color", 0, 1, 0, 1, 0},
    [OPT_CHAT_LINKS] = {"options.chat.links", 0, 1, 0, 1, 0},
    [OPT_CHAT_OPACITY] = {"options.chat.opacity", 1, 0, 0, 1, 0},
    [OPT_CHAT_LINKS_PROMPT] = {"options.chat.links.prompt", 0, 1, 0, 1, 0},
    [OPT_CHAT_SCALE] = {"options.chat.scale", 1, 0, 0, 1, 0},
    [OPT_CHAT_WIDTH] = {"options.chat.width", 1, 0, 0, 1, 0},
    [OPT_CHAT_HEIGHT_FOCUSED] = {"options.chat.height.focused", 1, 0, 0, 1, 0},
    [OPT_CHAT_HEIGHT_UNFOCUSED] = {"options.chat.height.unfocused", 1, 0, 0, 1, 0},
    [OPT_FORCE_UNICODE_FONT] = {"options.forceUnicodeFont", 0, 1, 0, 1, 0},
    [OPT_REDUCED_DEBUG_INFO] = {"options.reducedDebugInfo", 0, 1, 0, 1, 0},
    [OPT_NARRATOR] = {"options.narrator", 0, 0, 0, 1, 0},
    [OPT_MAIN_HAND] = {"options.mainHand", 0, 0, 0, 1, 0},
    [OPT_ATTACK_INDICATOR] = {"options.attackIndicator", 0, 0, 0, 1, 0},
    [OPT_SHOW_SUBTITLES] = {"options.showSubtitles", 0, 1, 0, 1, 0},
    [OPT_REALMS_NOTIFICATIONS] = {"options.realmsNotifications", 0, 1, 0, 1, 0},
    [OPT_AUTO_JUMP] = {"options.autoJump", 0, 1, 0, 1, 0},
};

/* valueMax: the render distance's is g_view_max (options.h), 32 unless a mod raised it */
static float opt_max(int opt) { return opt == OPT_RENDER_DISTANCE ? (float)g_view_max : OPTS[opt].max; }
static float snap_clamp(int opt, float f) {
    const OptDef *d = &OPTS[opt];
    if (d->step > 0.0f) f = d->step * (float)floor((double)(f / d->step) + 0.5);
    return clampf(f, d->min, opt_max(opt));
}
static float opt_normalize(int opt, float f) { const OptDef *d = &OPTS[opt]; return clampf((snap_clamp(opt, f) - d->min) / (opt_max(opt) - d->min), 0.0f, 1.0f); }
static float opt_denormalize(int opt, float f) { const OptDef *d = &OPTS[opt]; return snap_clamp(opt, d->min + (opt_max(opt) - d->min) * clampf(f, 0.0f, 1.0f)); }

static float opt_get_float(int opt) {
    switch (opt) {
    case OPT_FOV: return 70.0f + g_options.fov * 40.0f;
    case OPT_GAMMA: return g_options.gamma;
    case OPT_SENSITIVITY: return g_options.mouse_sensitivity;
    case OPT_FRAMERATE_LIMIT: return (float)g_options.max_fps;
    case OPT_RENDER_DISTANCE: return (float)g_options.render_distance;
    case OPT_MIPMAP_LEVELS: return (float)g_options.mipmap_levels;
    case OPT_CHAT_OPACITY: return g_options.chat_opacity;
    case OPT_CHAT_SCALE: return g_options.chat_scale;
    case OPT_CHAT_WIDTH: return g_options.chat_width;
    case OPT_CHAT_HEIGHT_FOCUSED: return g_options.chat_height_focused;
    case OPT_CHAT_HEIGHT_UNFOCUSED: return g_options.chat_height_unfocused;
    default: return 0.0f;
    }
}

static void apply_render_settings(Game *g) {
    g_leaves_fancy = g_options.fancy_graphics;
    if (!g->world) return;
    RenderSettings rs;
    rs.render_distance = g_options.render_distance;
    rs.smooth_lighting = g_options.ao;
    rs.fancy_graphics = g_options.fancy_graphics;
    rs.mipmap_levels = g_options.mipmap_levels;
    rs.biome_blend = 1;
    chunks_settings_changed(&rs);
}

static void opt_set_float(Game *g, int opt, float f) {
    switch (opt) {
    case OPT_SENSITIVITY: g_options.mouse_sensitivity = f; break;
    case OPT_FOV: g_options.fov = (f - 70.0f) / 40.0f; break;
    case OPT_GAMMA: g_options.gamma = f; break;
    case OPT_FRAMERATE_LIMIT: g_options.max_fps = (int)f; break;
    case OPT_MIPMAP_LEVELS: {
        int old = g_options.mipmap_levels;
        g_options.mipmap_levels = (int)f;
        /* GameSettings.setOptionFloatValue: setMipmapLevels then scheduleResourcesRefresh. The level feeds the
         * Stitcher's padding, so the atlas has to be laid out again, not merely re-uploaded. */
        if (old != (int)f) { game_refresh_resources(g); apply_render_settings(g); }
        break;
    }
    case OPT_RENDER_DISTANCE: {
        int old = g_options.render_distance;
        g_options.render_distance = (int)f;
        if (old != (int)f) apply_render_settings(g);
        break;
    }
    /* GameSettings.setOptionFloatValue: each of the chat's sliders calls GuiNewChat.refreshChat */
    case OPT_CHAT_OPACITY: g_options.chat_opacity = f; hud_chat_refresh(g); break;
    case OPT_CHAT_SCALE: g_options.chat_scale = f; hud_chat_refresh(g); break;
    case OPT_CHAT_WIDTH: g_options.chat_width = f; hud_chat_refresh(g); break;
    case OPT_CHAT_HEIGHT_FOCUSED: g_options.chat_height_focused = f; hud_chat_refresh(g); break;
    case OPT_CHAT_HEIGHT_UNFOCUSED: g_options.chat_height_unfocused = f; hud_chat_refresh(g); break;
    default: break;
    }
}

static int opt_get_bool(int opt) {
    switch (opt) {
    case OPT_INVERT_MOUSE: return g_options.invert_mouse;
    case OPT_VIEW_BOBBING: return g_options.bob_view;
    case OPT_ANAGLYPH: return g_options.anaglyph;
    case OPT_FBO_ENABLE: return g_options.fbo_enable;
    case OPT_USE_FULLSCREEN: return g_options.fullscreen;
    case OPT_ENABLE_VSYNC: return g_options.vsync;
    case OPT_USE_VBO: return g_options.use_vbo;
    case OPT_TOUCHSCREEN: return g_options.touchscreen;
    case OPT_SNOOPER_ENABLED: return g_options.snooper_enabled;
    case OPT_FORCE_UNICODE_FONT: return g_options.force_unicode_font;
    case OPT_REDUCED_DEBUG_INFO: return g_options.reduced_debug_info;
    case OPT_ENTITY_SHADOWS: return g_options.entity_shadows;
    case OPT_SHOW_SUBTITLES: return g_options.show_subtitles;
    case OPT_REALMS_NOTIFICATIONS: return g_options.realms_notifications;
    case OPT_AUTO_JUMP: return g_options.auto_jump;
    case OPT_CHAT_COLOR: return g_options.chat_colors;
    case OPT_CHAT_LINKS: return g_options.chat_links;
    case OPT_CHAT_LINKS_PROMPT: return g_options.chat_links_prompt;
    default: return 0;
    }
}

static const char *pick_translation(const char *const *arr, int n, int i) { return i18n(arr[(i < 0 || i >= n) ? 0 : i]); }

/* GameSettings.getKeyBinding */
static void opt_label(int opt, char *out, size_t n) {
    const OptDef *d = &OPTS[opt];
    int k = snprintf(out, n, "%s: ", i18n(d->key));
    char *p = out + k;
    size_t rem = n - (size_t)k;
    if (d->is_float) {
        float f = opt_get_float(opt), f2 = opt_normalize(opt, f);
        if (opt == OPT_SENSITIVITY) {
            if (f2 == 0.0f) snprintf(p, rem, "%s", i18n("options.sensitivity.min"));
            else if (f2 == 1.0f) snprintf(p, rem, "%s", i18n("options.sensitivity.max"));
            else snprintf(p, rem, "%d%%", (int)(f2 * 200.0f));
        } else if (opt == OPT_FOV) {
            if (f == 70.0f) snprintf(p, rem, "%s", i18n("options.fov.min"));
            else if (f == 110.0f) snprintf(p, rem, "%s", i18n("options.fov.max"));
            else snprintf(p, rem, "%d", (int)f);
        } else if (opt == OPT_FRAMERATE_LIMIT) {
            char num[16];
            snprintf(num, sizeof num, "%d", (int)f);
            if (f == d->max) snprintf(p, rem, "%s", i18n("options.framerateLimit.max"));
            else snprintf(p, rem, "%s", i18n_fmt("options.framerate", num));
        } else if (opt == OPT_GAMMA) {
            if (f2 == 0.0f) snprintf(p, rem, "%s", i18n("options.gamma.min"));
            else if (f2 == 1.0f) snprintf(p, rem, "%s", i18n("options.gamma.max"));
            else snprintf(p, rem, "+%d%%", (int)(f2 * 100.0f));
        } else if (opt == OPT_RENDER_DISTANCE) {
            char num[16];
            snprintf(num, sizeof num, "%d", (int)f);
            snprintf(p, rem, "%s", i18n_fmt("options.chunks", num));
        } else if (opt == OPT_MIPMAP_LEVELS) {
            if (f == 0.0f) snprintf(p, rem, "%s", i18n("options.off"));
            else snprintf(p, rem, "%d", (int)f);
        } else if (opt == OPT_CHAT_OPACITY) {
            snprintf(p, rem, "%d%%", (int)(f2 * 90.0f + 10.0f));
        } else if (opt == OPT_CHAT_HEIGHT_FOCUSED || opt == OPT_CHAT_HEIGHT_UNFOCUSED) {
            /* GuiNewChat.calculateChatboxHeight */
            snprintf(p, rem, "%dpx", (int)floor((double)(f2 * 160.0f + 20.0f)));
        } else if (opt == OPT_CHAT_WIDTH) {
            /* GuiNewChat.calculateChatboxWidth */
            snprintf(p, rem, "%dpx", (int)floor((double)(f2 * 280.0f + 40.0f)));
        } else if (f2 == 0.0f) {
            snprintf(p, rem, "%s", i18n("options.off"));
        } else {
            snprintf(p, rem, "%d%%", (int)(f2 * 100.0f));
        }
        return;
    }
    if (d->is_bool) { snprintf(p, rem, "%s", i18n(opt_get_bool(opt) ? "options.on" : "options.off")); return; }
    static const char *const GUISCALES[] = {"options.guiScale.auto", "options.guiScale.small", "options.guiScale.normal", "options.guiScale.large"};
    static const char *const PARTICLES[] = {"options.particles.all", "options.particles.decreased", "options.particles.minimal"};
    static const char *const AOS[] = {"options.ao.off", "options.ao.min", "options.ao.max"};
    static const char *const CLOUDS[] = {"options.off", "options.clouds.fast", "options.clouds.fancy"};
    static const char *const ATTACK[] = {"options.off", "options.attack.crosshair", "options.attack.hotbar"};
    static const char *const CHATVIS[] = {"options.chat.visibility.full", "options.chat.visibility.system", "options.chat.visibility.hidden"};
    switch (opt) {
    case OPT_CHAT_VISIBILITY: snprintf(p, rem, "%s", pick_translation(CHATVIS, 3, g_options.chat_visibility)); return;
    case OPT_NARRATOR: {
        static const char *const NARRATOR[4] = {"options.narrator.off", "options.narrator.all", "options.narrator.chat",
                                                "options.narrator.system"};
        if (narrator_active()) snprintf(p, rem, "%s", pick_translation(NARRATOR, 4, g_options.narrator));
        else snprintf(p, rem, "%s", i18n("options.narrator.notavailable"));
        return;
    }
    case OPT_MAIN_HAND: snprintf(p, rem, "%s", i18n(g_options.main_hand_right ? "options.mainHand.right" : "options.mainHand.left")); return;
    case OPT_GUI_SCALE: snprintf(p, rem, "%s", pick_translation(GUISCALES, 4, g_options.gui_scale)); break;
    case OPT_PARTICLES: snprintf(p, rem, "%s", pick_translation(PARTICLES, 3, g_options.particles)); break;
    case OPT_AMBIENT_OCCLUSION: snprintf(p, rem, "%s", pick_translation(AOS, 3, g_options.ao)); break;
    case OPT_RENDER_CLOUDS: snprintf(p, rem, "%s", pick_translation(CLOUDS, 3, g_options.render_clouds)); break;
    case OPT_ATTACK_INDICATOR: snprintf(p, rem, "%s", pick_translation(ATTACK, 3, g_options.attack_indicator)); break;
    case OPT_GRAPHICS:
        if (g_options.fancy_graphics) snprintf(p, rem, "%s", i18n("options.graphics.fancy"));
        else snprintf(p, rem, "%s", i18n("options.graphics.fast"));
        break;
    default: break;
    }
}

static void recompute_scaled(Game *g) {
    int scale = 1;
    int limit = g_options.gui_scale ? g_options.gui_scale : 1000;
    while (scale < limit && g->display_width / (scale + 1) >= 320 && g->display_height / (scale + 1) >= 240) scale++;
    if (gui_is_unicode() && scale % 2 != 0 && scale != 1) scale--;
    g->scale_factor = scale;
    g->scaled_width = (g->display_width + scale - 1) / scale;
    g->scaled_height = (g->display_height + scale - 1) / scale;
}

/* GameSettings.setOptionValue(option, n) + saveOptions (the screens' buttons pass 1; a Forge mod's GameSettings any n) */
static void opt_cycle_n(Game *g, int opt, int n) {
    switch (opt) {
    case OPT_RENDER_DISTANCE: opt_set_float(g, opt, clampf((float)(g_options.render_distance + n), OPTS[opt].min, opt_max(opt))); break;
    case OPT_INVERT_MOUSE: g_options.invert_mouse = !g_options.invert_mouse; break;
    case OPT_GUI_SCALE: g_options.gui_scale = (g_options.gui_scale + n) & 3; break;
    case OPT_PARTICLES: g_options.particles = (g_options.particles + n) % 3; break;
    case OPT_VIEW_BOBBING: g_options.bob_view = !g_options.bob_view; break;
    case OPT_RENDER_CLOUDS: g_options.render_clouds = (g_options.render_clouds + n) % 3; break;
    case OPT_ANAGLYPH: g_options.anaglyph = !g_options.anaglyph; game_refresh_resources(g); break;   /* mc.refreshResources */
    case OPT_FBO_ENABLE: g_options.fbo_enable = !g_options.fbo_enable; break;
    case OPT_SNOOPER_ENABLED: g_options.snooper_enabled = !g_options.snooper_enabled; break;
    case OPT_NARRATOR:
        /* only a working text-to-speech engine cycles the modes; otherwise the value drops to off */
        g_options.narrator = narrator_active() ? (g_options.narrator + n) % 4 : 0;
        narrator_announce_mode(g_options.narrator);
        break;
    case OPT_GRAPHICS: g_options.fancy_graphics = !g_options.fancy_graphics; apply_render_settings(g); break;
    case OPT_AMBIENT_OCCLUSION: g_options.ao = (g_options.ao + n) % 3; apply_render_settings(g); break;
    case OPT_TOUCHSCREEN: g_options.touchscreen = !g_options.touchscreen; break;
    case OPT_USE_FULLSCREEN: g_options.fullscreen = !g_options.fullscreen; plat_set_fullscreen(g_options.fullscreen); break;
    case OPT_ENABLE_VSYNC: g_options.vsync = !g_options.vsync; plat_set_vsync(g_options.vsync); break;
    case OPT_ENTITY_SHADOWS: g_options.entity_shadows = !g_options.entity_shadows; break;
    case OPT_USE_VBO: g_options.use_vbo = !g_options.use_vbo; apply_render_settings(g); break;   /* loadRenderers */
    case OPT_ATTACK_INDICATOR: g_options.attack_indicator = (g_options.attack_indicator + n) % 3; break;
    case OPT_SHOW_SUBTITLES: g_options.show_subtitles = !g_options.show_subtitles; break;
    case OPT_REALMS_NOTIFICATIONS: g_options.realms_notifications = !g_options.realms_notifications; break;
    case OPT_AUTO_JUMP: g_options.auto_jump = !g_options.auto_jump; break;
    case OPT_CHAT_VISIBILITY: g_options.chat_visibility = (g_options.chat_visibility + n) % 3; break;
    case OPT_CHAT_COLOR: g_options.chat_colors = !g_options.chat_colors; break;
    case OPT_CHAT_LINKS: g_options.chat_links = !g_options.chat_links; break;
    case OPT_CHAT_LINKS_PROMPT: g_options.chat_links_prompt = !g_options.chat_links_prompt; break;
    case OPT_REDUCED_DEBUG_INFO: g_options.reduced_debug_info = !g_options.reduced_debug_info; break;
    case OPT_MAIN_HAND: g_options.main_hand_right = !g_options.main_hand_right; break;
    case OPT_FORCE_UNICODE_FONT:
        g_options.force_unicode_font = !g_options.force_unicode_font;
        font_init(gui_is_unicode());   /* setUnicodeFlag(isCurrentLocaleUnicode() || forceUnicodeFont) */
        recompute_scaled(g);
        break;
    default: break;
    }
    gui_save_options(g);
}
static void opt_cycle(Game *g, int opt) { opt_cycle_n(g, opt, 1); }

/* ================================================================== [fgmisc] a Forge mod's GameSettings
 * Minecraft.gameSettings is the engine's options (java/full/net/minecraft/client/settings/GameSettings.java): its
 * option calls, by GameSettings.Options ordinal, are the ones the screens above make, and a field a mod sets arrives
 * as an options.txt line (options_set), after which what vanilla does on its own when that field changes is done
 * here - the frame reads renderDistanceChunks (RenderGlobal.setupTerrain loads the renderers again) and guiScale
 * (ScaledResolution) as they are; anything else waits for whatever reads it, as in vanilla. */
float gui_option_float(int opt) { return opt >= 0 && opt < OPT_COUNT ? opt_get_float(opt) : 0.0f; }
int gui_option_bool(int opt) {
    if (opt == OPT_ENABLE_WEAK_ATTACKS) return g_options.enable_weak_attacks;
    return opt >= 0 && opt < OPT_COUNT ? opt_get_bool(opt) : 0;
}
void gui_option_label(int opt, char *out, size_t n) {
    if (opt >= 0 && opt < OPT_COUNT && n) opt_label(opt, out, n);
    else if (n) out[0] = 0;
}
void gui_option_set_float(Game *g, int opt, float f) { if (opt >= 0 && opt < OPT_COUNT) opt_set_float(g, opt, f); }
void gui_option_cycle(Game *g, int opt, int n) { if (opt >= 0 && opt < OPT_COUNT) opt_cycle_n(g, opt, n); }
void gui_option_changed(Game *g, const char *key) {
    if (!strcmp(key, "renderDistance")) apply_render_settings(g);
    else if (!strcmp(key, "guiScale") || !strcmp(key, "forceUnicodeFont")) {
        if (!strcmp(key, "forceUnicodeFont")) font_init(gui_is_unicode());
        recompute_scaled(g);
        if (g->screen && (g->screen->width != g->scaled_width || g->screen->height != g->scaled_height)) {
            g->screen->width = g->scaled_width;
            g->screen->height = g->scaled_height;
            if (g->screen->cls->init) g->screen->cls->init(g->screen, g);
        }
    }
}

/* UltraFPS (gui_ultrafps.c): a setting that changes the meshes */
void gui_apply_render_settings(Game *g) { apply_render_settings(g); }

/* ================================================================== widgets */
enum { W_BUTTON, W_OPTION, W_SLIDER, W_SOUND, W_LOCK };
typedef struct {
    int kind, opt, locked;
    Slider s;              /* s.b is the button */
} Widget;

#define MAX_WIDGETS 40
typedef struct { Widget w[MAX_WIDGETS]; int n; int selected; } Widgets;

static Widget *w_add(Widgets *ws, int kind, int id, int x, int y, int w, int h, const char *label) {
    Widget *wd = &ws->w[ws->n < MAX_WIDGETS ? ws->n++ : MAX_WIDGETS - 1];
    memset(wd, 0, sizeof *wd);
    wd->kind = kind;
    button_init(&wd->s.b, id, x, y, w, h, label ? label : "");
    screen_button_ref(&wd->s.b);   /* [forgegui2] in the screen's buttonList, as vanilla's initGui adds it there */
    return wd;
}

static Widget *w_option(Widgets *ws, int opt, int x, int y) {
    char label[128];
    opt_label(opt, label, sizeof label);
    Widget *wd = w_add(ws, OPTS[opt].is_float ? W_SLIDER : W_OPTION, opt, x, y, 150, 20, label);
    wd->opt = opt;
    if (OPTS[opt].is_float) wd->s.value = opt_normalize(opt, opt_get_float(opt));
    return wd;
}

static Widget *w_find(Widgets *ws, int id) {
    for (int i = 0; i < ws->n; i++) if (ws->w[i].s.b.id == id) return &ws->w[i];
    return NULL;
}

static void sound_label(int cat, char *out, size_t n) {
    static const char *const NAMES[10] = {"master", "music", "record", "weather", "block", "hostile", "neutral", "player", "ambient", "voice"};
    char key[64];
    snprintf(key, sizeof key, "soundCategory.%s", NAMES[cat]);
    float f = g_options.sound_volume[cat];
    if (f == 0.0f) snprintf(out, n, "%s: %s", i18n(key), i18n("options.off"));
    else snprintf(out, n, "%s: %d%%", i18n(key), (int)(f * 100.0f));
}

/* GuiButton.drawButton incl. GuiOptionSlider/sound slider mouseDragged */
static void w_draw(Game *g, Widget *wd, int mx, int my) {
    Button *b = &wd->s.b;
    if (!b->visible || b->removed) return;
    if (wd->kind == W_SLIDER && wd->s.dragging) {
        float v = clampf((float)(mx - (b->x + 4)) / (float)(b->w - 8), 0.0f, 1.0f);
        float f = opt_denormalize(wd->opt, v);
        opt_set_float(g, wd->opt, f);
        wd->s.value = opt_normalize(wd->opt, f);
        opt_label(wd->opt, b->label, sizeof b->label);
    } else if (wd->kind == W_SOUND && wd->s.dragging) {
        wd->s.value = clampf((float)(mx - (b->x + 4)) / (float)(b->w - 8), 0.0f, 1.0f);
        g_options.sound_volume[b->id] = wd->s.value;
        gui_save_options(g);
        sound_label(b->id, b->label, sizeof b->label);
    }
    if (wd->kind == W_SLIDER || wd->kind == W_SOUND) {
        slider_draw(&wd->s, mx, my);
    } else if (wd->kind == W_LOCK) {
        tex_bind("textures/gui/widgets.png");
        glColor4f(1, 1, 1, 1);
        int hov = mx >= b->x && my >= b->y && mx < b->x + b->w && my < b->y + b->h;
        int v = !b->enabled ? 186 : hov ? 166 : 146;
        gui_draw_tex(b->x, b->y, wd->locked ? 0 : 20, v, b->w, b->h);
    } else {
        button_draw(b, mx, my);
    }
}

static void ws_draw(Game *g, Widgets *ws, int mx, int my) { for (int i = 0; i < ws->n; i++) w_draw(g, &ws->w[i], mx, my); }

/* GuiScreen.actionPerformed of an options screen, with the widget it acts on */
typedef void (*WidgetAction)(Screen *s, Game *g, Widget *wd);
static Widgets *ws_pressing;
static WidgetAction ws_acting;

/* [forgegui4] game.c ScreenAction for a widget list's press: the button Pre left as one of the list's widgets, or
 * another (one of the screen's kept elsewhere, a mod's) as a plain button the screen switches on by id */
static void ws_act(Screen *s, Game *g, Button *act) {
    static Widget other;
    Widgets *ws = ws_pressing;
    Widget *aw = NULL;
    for (int k = 0; ws && k < ws->n && !aw; k++) if (&ws->w[k].s.b == act) { aw = &ws->w[k]; ws->selected = k; }
    if (!aw) {
        memset(&other, 0, sizeof other);
        other.kind = W_BUTTON;
        other.s.b = *act;
        aw = &other;
    }
    if (ws_acting) ws_acting(s, g, aw);
}

/* GuiScreen.mouseClicked for widget lists: [forgegui4] every widget the press is on, in the list's order (sound
 * played except for sound sliders) - GuiButton.mousePressed first (a slider takes the value under the pointer and
 * starts dragging), then [forgegui2] Forge's ActionPerformedEvent.Pre (cancelled: nothing more, the loop ends), the
 * press sound of the button it left, actionPerformed with it (act: one of this list, or another - one of the screen's
 * kept elsewhere, a mod's - as a plain button the screen switches on by id) and Post; then [forgegui3] the mods'
 * buttons (game.c screen_mods_press). 0 when nothing was acted on, 1 when something was, 2 when the screen is no
 * longer up. */
static int ws_press(Game *g, Widgets *ws, int mx, int my, int button, WidgetAction act) {
    unsigned shown = screen_shown();
    int pressed = 0, r;
    if (button != 0) return 0;
    ws_pressing = ws;
    ws_acting = act;
    for (int i = 0; i < ws->n; i++) {
        Widget *wd = &ws->w[i];
        Button *b = &wd->s.b, *a;
        if (!button_hit(b, mx, my)) continue;
        if (wd->kind == W_SLIDER) {
            wd->s.value = clampf((float)(mx - (b->x + 4)) / (float)(b->w - 8), 0.0f, 1.0f);
            opt_set_float(g, wd->opt, opt_denormalize(wd->opt, wd->s.value));
            opt_label(wd->opt, b->label, sizeof b->label);
            wd->s.dragging = 1;
        } else if (wd->kind == W_SOUND) {
            wd->s.value = clampf((float)(mx - (b->x + 4)) / (float)(b->w - 8), 0.0f, 1.0f);
            g_options.sound_volume[b->id] = wd->s.value;
            gui_save_options(g);
            sound_label(b->id, b->label, sizeof b->label);
            wd->s.dragging = 1;
        }
        int go = screen_button_act(b, &a);
        if (screen_shown() != shown) return 2;
        if (!go) return pressed;
        Widget *aw = NULL;
        for (int k = 0; a && k < ws->n && !aw; k++) if (&ws->w[k].s.b == a) aw = &ws->w[k];
        ws->selected = aw ? (int)(aw - ws->w) : -1;
        if (!aw || aw->kind != W_SOUND) gui_play_click();   /* GuiScreenOptionsSounds.Button.playPressSound: none */
        pressed |= a != NULL;
        if (!screen_button_done(ws_act, a)) return 2;
    }
    r = screen_mods_press(mx, my, ws_act);
    return r == 2 ? 2 : pressed | r;
}

static void ws_release(Widgets *ws, int button) {
    if (button != 0 || ws->selected < 0 || ws->selected >= ws->n) return;
    Widget *wd = &ws->w[ws->selected];
    if (wd->kind == W_SOUND && wd->s.dragging) gui_play_click();
    wd->s.dragging = 0;
    ws->selected = -1;
}

/* ================================================================== GuiOptions */
static const ScreenClass *parent_from_index(int i) { return i == 1 ? &MAIN_MENU_CLASS : i == 2 ? &PAUSE_CLASS : NULL; }
static int parent_to_index(const ScreenClass *c) { return c == &MAIN_MENU_CLASS ? 1 : c == &PAUSE_CLASS ? 2 : 0; }

typedef struct {
    Widgets ws;
    const ScreenClass *parent;
} OptionsData;

static void difficulty_text(Game *g, char *out, size_t n) {
    static const char *const D[4] = {"options.difficulty.peaceful", "options.difficulty.easy", "options.difficulty.normal", "options.difficulty.hard"};
    snprintf(out, n, "%s: %s", i18n("options.difficulty"), i18n(D[g->world ? g->world->info.difficulty & 3 : 2]));
}

static void options_init(Screen *s, Game *g) {
    OptionsData *d = s->data;
    Widgets *ws = &d->ws;
    ws->n = 0;
    ws->selected = -1;
    int n = 0;
    w_option(ws, OPT_FOV, s->width / 2 - 155 + n % 2 * 160, s->height / 6 - 12 + 24 * (n >> 1));
    n++;
    int x = s->width / 2 - 155 + n % 2 * 160, y = s->height / 6 - 12 + 24 * (n >> 1);
    if (g->world) {
        char label[128];
        difficulty_text(g, label, sizeof label);
        Widget *diff = w_add(ws, W_BUTTON, 108, x, y, 150, 20, label);
        /* the lock and the button work only for the player who runs the integrated server (isSingleplayer) */
        if (net_is_local() && !g->world->info.hardcore) {
            diff->s.b.w -= 20;
            Widget *lock = w_add(ws, W_LOCK, 109, x + diff->s.b.w, y, 20, 20, "");
            lock->locked = g->world->info.difficulty_locked;
            lock->s.b.enabled = !lock->locked;
            diff = w_find(ws, 108);
            diff->s.b.enabled = !lock->locked;
        } else {
            diff->s.b.enabled = 0;
        }
    } else {
        w_option(ws, OPT_REALMS_NOTIFICATIONS, x, y);
    }
    w_add(ws, W_BUTTON, 110, s->width / 2 - 155, s->height / 6 + 48 - 6, 150, 20, i18n("options.skinCustomisation"));
    w_add(ws, W_BUTTON, 106, s->width / 2 + 5, s->height / 6 + 48 - 6, 150, 20, i18n("options.sounds"));
    w_add(ws, W_BUTTON, 101, s->width / 2 - 155, s->height / 6 + 72 - 6, 150, 20, i18n("options.video"));
    w_add(ws, W_BUTTON, 100, s->width / 2 + 5, s->height / 6 + 72 - 6, 150, 20, i18n("options.controls"));
    w_add(ws, W_BUTTON, 102, s->width / 2 - 155, s->height / 6 + 96 - 6, 150, 20, i18n("options.language"));
    w_add(ws, W_BUTTON, 103, s->width / 2 + 5, s->height / 6 + 96 - 6, 150, 20, i18n("options.chat.title"));
    w_add(ws, W_BUTTON, 105, s->width / 2 - 155, s->height / 6 + 120 - 6, 150, 20, i18n("options.resourcepack"));
    w_add(ws, W_BUTTON, 104, s->width / 2 + 5, s->height / 6 + 120 - 6, 150, 20, i18n("options.snooper.view"));
    w_add(ws, W_BUTTON, 200, s->width / 2 - 100, s->height / 6 + 168, 200, 20, i18n("gui.done"));
}

static void options_draw(Screen *s, Game *g, int mx, int my, float partial) {
    (void)partial;
    OptionsData *d = s->data;
    gui_draw_default_background(g);
    font_draw_centered(i18n("options.title"), s->width / 2, 15, 0xFFFFFF);
    ws_draw(g, &d->ws, mx, my);
}

static void difficulty_lock_confirm(Game *g, int yes, int id, const char *arg) {
    (void)id;
    const ScreenClass *parent = parent_from_index(atoi(arg));
    if (yes && g->world) g->world->info.difficulty_locked = 1;
    game_display_screen(g, screen_options_for(parent));
}

static void options_action(Screen *s, Game *g, Widget *wd) {   /* GuiOptions.actionPerformed */
    OptionsData *d = s->data;
    Button *b = &wd->s.b;
    if (wd->kind == W_OPTION) {
        opt_cycle(g, wd->opt);
        opt_label(wd->opt, b->label, sizeof b->label);
        return;
    }
    switch (b->id) {
    case 108:
        if (g->world) {
            g->world->info.difficulty = (g->world->info.difficulty + 1) % 4;
            difficulty_text(g, b->label, sizeof b->label);
        }
        return;
    case 109:
        if (g->world) {
            static const char *const D[4] = {"options.difficulty.peaceful", "options.difficulty.easy", "options.difficulty.normal", "options.difficulty.hard"};
            char q[512], arg[8];
            snprintf(q, sizeof q, "%s", i18n_fmt("difficulty.lock.question", i18n(D[g->world->info.difficulty & 3])));
            snprintf(arg, sizeof arg, "%d", parent_to_index(d->parent));
            game_display_screen(g, screen_yes_no(difficulty_lock_confirm, i18n("difficulty.lock.title"), q, NULL, NULL, 109, arg, 0));
        }
        return;
    case 106: gui_save_options(g); game_display_screen(g, screen_sounds(s)); return;
    case 101: gui_save_options(g); game_display_screen(g, screen_video_settings(s)); return;
    case 100: gui_save_options(g); game_display_screen(g, screen_controls(s)); return;
    case 102: gui_save_options(g); game_display_screen(g, screen_language(s)); return;
    case 103: gui_save_options(g); game_display_screen(g, screen_chat_options(s)); return;
    case 105: gui_save_options(g); game_display_screen(g, screen_resource_packs(s)); return;
    case 104: gui_save_options(g); game_display_screen(g, screen_snooper(s)); return;
    case 110: gui_save_options(g); game_display_screen(g, screen_skin_customisation(s)); return;
    case 200: {
        const ScreenClass *parent = d->parent;
        gui_save_options(g);
        game_display_screen(g, screen_recreate(parent, NULL));
        return;
    }
    default: return;
    }
}

static void options_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    OptionsData *d = s->data;
    ws_press(g, &d->ws, x, y, button, options_action);
}

static void options_mouse_up(Screen *s, Game *g, int x, int y, int button) {
    (void)g; (void)x; (void)y;
    ws_release(&((OptionsData *)s->data)->ws, button);
}

static void options_key(Screen *s, Game *g, int key, uint32_t chr) {
    (void)s; (void)chr;
    if (key == KEY_ESCAPE) {
        gui_save_options(g);
        game_display_screen(g, NULL);
    }
}

static void options_close(Screen *s, Game *g) { (void)g; free(s->data); s->data = NULL; }

const ScreenClass OPTIONS_CLASS = {.name = "GuiOptions", .init = options_init, .draw = options_draw,
    .key = options_key, .mouse_down = options_mouse_down, .mouse_up = options_mouse_up, .close = options_close,
    .pauses_game = 1};

Screen *screen_options_for(const ScreenClass *parent_cls) {
    OptionsData *d = xcalloc(1, sizeof *d);
    d->parent = parent_cls;
    return screen_new(&OPTIONS_CLASS, d);
}

Screen *screen_options(Screen *parent) { return screen_options_for(parent ? parent->cls : NULL); }

const ScreenClass *screen_options_parent(const Screen *s) {
    if (!s || s->cls != &OPTIONS_CLASS || !s->data) return NULL;
    return ((OptionsData *)s->data)->parent;
}

/* back navigation for sub screens of GuiOptions: parent is the options screen, grandparent its parent */
typedef struct { const ScreenClass *parent, *grandparent; } BackRef;

static BackRef backref_from(Screen *parent) {
    BackRef r;
    r.parent = parent ? parent->cls : NULL;
    r.grandparent = screen_options_parent(parent);
    return r;
}

static Screen *backref_screen(BackRef r) { return screen_recreate(r.parent, r.grandparent); }

/* ================================================================== GuiVideoSettings */
typedef struct {
    Widgets done;
    ScrollList list;
    Widget rows[16][2];
    int has[16][2];
    int nrows;
    int pressed_row, pressed_col;
    BackRef back;
} VideoData;

static const int VIDEO_OPTIONS[] = {
    OPT_GRAPHICS, OPT_RENDER_DISTANCE, OPT_AMBIENT_OCCLUSION, OPT_FRAMERATE_LIMIT, OPT_ANAGLYPH, OPT_VIEW_BOBBING, OPT_GUI_SCALE,
    OPT_ATTACK_INDICATOR, OPT_GAMMA, OPT_RENDER_CLOUDS, OPT_PARTICLES, OPT_USE_FULLSCREEN, OPT_ENABLE_VSYNC, OPT_MIPMAP_LEVELS,
    OPT_USE_VBO, OPT_ENTITY_SHADOWS
};

static void video_make_widget(Widget *wd, int opt, int x) {
    char label[128];
    memset(wd, 0, sizeof *wd);
    opt_label(opt, label, sizeof label);
    wd->kind = OPTS[opt].is_float ? W_SLIDER : W_OPTION;
    wd->opt = opt;
    button_init(&wd->s.b, opt, x, 0, 150, 20, label);
    if (OPTS[opt].is_float) wd->s.value = opt_normalize(opt, opt_get_float(opt));
}

static void video_draw_entry(ScrollList *l, int index, int x, int y, int w, int h, int mx, int my, int hovered) {
    (void)x; (void)w; (void)h; (void)hovered;
    VideoData *d = l->ctx;
    for (int c = 0; c < 2; c++) {
        if (!d->has[index][c]) continue;
        d->rows[index][c].s.b.y = y;
        w_draw(&g_game, &d->rows[index][c], mx, my);
    }
}

/* OpenGlHelper.vboSupported: OpenGL 1.5, or GL_ARB_vertex_buffer_object */
static int gl_vbo_supported(void) {
    const char *v = (const char *)glGetString(GL_VERSION);
    int major = 0, minor = 0;
    if (v && sscanf(v, "%d.%d", &major, &minor) == 2 && (major > 1 || (major == 1 && minor >= 5))) return 1;
    const char *ext = (const char *)glGetString(GL_EXTENSIONS);
    return ext && strstr(ext, "GL_ARB_vertex_buffer_object") != NULL;
}

static void video_init(Screen *s, Game *g) {
    (void)g;
    VideoData *d = s->data;
    d->done.n = 0;
    d->done.selected = -1;
    /* initGui: Done, 200 wide at height - 27, alone. Under --ultrafps "UltraFPS Settings..." shares the row with it,
     * the two 150 wide as on vanilla's two-button screens (GuiScreenResourcePacks' Open Pack Folder / Done). In
     * normal mode the screen stays vanilla's: SlopCraft's own settings (the memory profile, memprofile.h) are the
     * Config of the "SlopCraft" entry on the Mods screen (gui_menus.c), as Forge's are of its own entry there. */
    if (g_ultrafps) {
        w_add(&d->done, W_BUTTON, 201, s->width / 2 - 155, s->height - 27, 150, 20, "UltraFPS Settings...");
        w_add(&d->done, W_BUTTON, 200, s->width / 2 + 5, s->height - 27, 150, 20, i18n("gui.done"));
    } else {
        w_add(&d->done, W_BUTTON, 200, s->width / 2 - 100, s->height - 27, 200, 20, i18n("gui.done"));
    }
    float amount = d->list.amount;
    sl_init(&d->list, s->width, s->height, 32, s->height - 32, 25, 400, s->width / 2 + 124 + 32);
    d->list.amount = amount;
    d->list.ctx = d;
    d->list.draw_entry = video_draw_entry;
    /* OpenGlHelper.vboSupported (GL 1.5 or ARB_vertex_buffer_object): all sixteen options; otherwise vanilla copies
     * the options up to USE_VBO into an array one shorter and stops, so Entity Shadows goes too and the last entry is
     * empty */
    int count = 16, opts[16];
    for (int i = 0; i < 16; i++) opts[i] = -1;
    if (gl_vbo_supported()) {
        for (int i = 0; i < 16; i++) opts[i] = VIDEO_OPTIONS[i];
    } else {
        for (int i = 0, k = 0; i < 16; i++) {
            if (VIDEO_OPTIONS[i] == OPT_USE_VBO) break;
            opts[k++] = VIDEO_OPTIONS[i];
        }
        count = 15;
    }
    d->nrows = 0;
    for (int i = 0; i < count; i += 2) {
        int r = d->nrows++;
        d->has[r][0] = opts[i] >= 0;
        d->has[r][1] = i < count - 1 && opts[i + 1] >= 0;
        if (d->has[r][0]) video_make_widget(&d->rows[r][0], opts[i], s->width / 2 - 155);
        if (d->has[r][1]) video_make_widget(&d->rows[r][1], opts[i + 1], s->width / 2 - 155 + 160);
    }
    d->list.size = d->nrows;
    d->pressed_row = -1;
}

static void video_draw(Screen *s, Game *g, int mx, int my, float partial) {
    (void)partial;
    VideoData *d = s->data;
    gui_draw_default_background(g);
    sl_draw(&d->list, g, mx, my);
    font_draw_centered(i18n("options.videoTitle"), s->width / 2, 5, 0xFFFFFF);
    ws_draw(g, &d->done, mx, my);
}

static void video_relayout_if_scaled(Screen *s, Game *g, int old_scale) {
    if (g_options.gui_scale == old_scale) return;
    recompute_scaled(g);
    s->width = g->scaled_width;
    s->height = g->scaled_height;
    video_init(s, g);
}

static void video_action(Screen *s, Game *g, Widget *wd) {   /* GuiVideoSettings.actionPerformed */
    VideoData *d = s->data;
    if (wd->s.b.id == 200) {
        BackRef back = d->back;
        gui_save_options(g);
        game_display_screen(g, backref_screen(back));
        return;
    }
    if (wd->s.b.id == 201) {   /* UltraFPS Settings... (--ultrafps only) */
        const ScreenClass *options_parent = d->back.grandparent;
        gui_save_options(g);
        game_display_screen(g, screen_ultrafps_settings(options_parent));
    }
}

static void video_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    VideoData *d = s->data;
    int old_scale = g_options.gui_scale;
    if (ws_press(g, &d->done, x, y, button, video_action) == 2) return;
    /* GuiListExtended.mouseClicked -> GuiOptionsRowList.Row.mousePressed */
    ScrollList *l = &d->list;
    l->mouse_x = x;
    if (sl_mouse_in_bounds(l, y)) {
        int idx = sl_index_at(l, x, y);
        if (idx >= 0) {
            for (int c = 0; c < 2; c++) {
                if (!d->has[idx][c]) continue;
                Widget *rw = &d->rows[idx][c];
                rw->s.b.y = sl_entry_y(l, idx);
                if (!button_hit(&rw->s.b, x, y)) continue;
                if (rw->kind == W_OPTION) {
                    opt_cycle(g, rw->opt);
                    opt_label(rw->opt, rw->s.b.label, sizeof rw->s.b.label);
                } else {
                    rw->s.value = clampf((float)(x - (rw->s.b.x + 4)) / (float)(rw->s.b.w - 8), 0.0f, 1.0f);
                    opt_set_float(g, rw->opt, opt_denormalize(rw->opt, rw->s.value));
                    opt_label(rw->opt, rw->s.b.label, sizeof rw->s.b.label);
                    rw->s.dragging = 1;
                }
                l->enabled = 0;
                break;
            }
        }
    }
    video_relayout_if_scaled(s, g, old_scale);
}

static void video_mouse_up(Screen *s, Game *g, int x, int y, int button) {
    (void)x; (void)y;
    VideoData *d = s->data;
    int old_scale = g_options.gui_scale;
    ws_release(&d->done, button);
    for (int r = 0; r < d->nrows; r++)
        for (int c = 0; c < 2; c++) if (d->has[r][c]) d->rows[r][c].s.dragging = 0;
    d->list.enabled = 1;
    video_relayout_if_scaled(s, g, old_scale);
}

static void video_wheel(Screen *s, Game *g, int delta) { (void)g; sl_wheel(&((VideoData *)s->data)->list, delta); }

const ScreenClass VIDEO_SETTINGS_CLASS = {.name = "GuiVideoSettings", .init = video_init, .draw = video_draw,
    .key = options_key, .mouse_down = video_mouse_down, .mouse_up = video_mouse_up, .wheel = video_wheel,
    .close = options_close, .pauses_game = 1};

Screen *screen_video_settings(Screen *parent) {
    VideoData *d = xcalloc(1, sizeof *d);
    d->back = backref_from(parent);
    return screen_new(&VIDEO_SETTINGS_CLASS, d);
}

/* back from the UltraFPS screen: Video Settings over GuiOptions over options_parent */
Screen *screen_video_settings_back(const ScreenClass *options_parent) {
    VideoData *d = xcalloc(1, sizeof *d);
    d->back.parent = &OPTIONS_CLASS;
    d->back.grandparent = options_parent;
    return screen_new(&VIDEO_SETTINGS_CLASS, d);
}

/* ================================================================== GuiScreenOptionsSounds */
typedef struct { Widgets ws; BackRef back; } SoundsData;

static void sounds_init(Screen *s, Game *g) {
    (void)g;
    SoundsData *d = s->data;
    Widgets *ws = &d->ws;
    ws->n = 0;
    ws->selected = -1;
    char label[128];
    int n = 0;
    sound_label(0, label, sizeof label);
    Widget *m = w_add(ws, W_SOUND, 0, s->width / 2 - 155 + n % 2 * 160, s->height / 6 - 12 + 24 * (n >> 1), 310, 20, label);
    m->s.value = g_options.sound_volume[0];
    n += 2;
    for (int c = 1; c < 10; c++) {
        sound_label(c, label, sizeof label);
        Widget *wd = w_add(ws, W_SOUND, c, s->width / 2 - 155 + n % 2 * 160, s->height / 6 - 12 + 24 * (n >> 1), 150, 20, label);
        wd->s.value = g_options.sound_volume[c];
        n++;
    }
    ++n;
    opt_label(OPT_SHOW_SUBTITLES, label, sizeof label);
    Widget *sub = w_add(ws, W_OPTION, 201, s->width / 2 - 75, s->height / 6 - 12 + 24 * (n >> 1), 150, 20, label);
    sub->opt = OPT_SHOW_SUBTITLES;
    w_add(ws, W_BUTTON, 200, s->width / 2 - 100, s->height / 6 + 168, 200, 20, i18n("gui.done"));
}

static void sounds_draw(Screen *s, Game *g, int mx, int my, float partial) {
    (void)partial;
    SoundsData *d = s->data;
    gui_draw_default_background(g);
    font_draw_centered(i18n("options.sounds.title"), s->width / 2, 15, 0xFFFFFF);
    ws_draw(g, &d->ws, mx, my);
}

static void sounds_action(Screen *s, Game *g, Widget *wd) {   /* GuiScreenOptionsSounds.actionPerformed */
    SoundsData *d = s->data;
    if (wd->s.b.id == 200) {
        BackRef back = d->back;
        gui_save_options(g);
        game_display_screen(g, backref_screen(back));
    } else if (wd->s.b.id == 201) {
        opt_cycle(g, OPT_SHOW_SUBTITLES);
        opt_label(OPT_SHOW_SUBTITLES, wd->s.b.label, sizeof wd->s.b.label);
    }
}

static void sounds_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    SoundsData *d = s->data;
    ws_press(g, &d->ws, x, y, button, sounds_action);
}

static void sounds_mouse_up(Screen *s, Game *g, int x, int y, int button) {
    (void)g; (void)x; (void)y;
    ws_release(&((SoundsData *)s->data)->ws, button);
}

const ScreenClass SOUNDS_CLASS = {.name = "GuiScreenOptionsSounds", .init = sounds_init, .draw = sounds_draw,
    .key = options_key, .mouse_down = sounds_mouse_down, .mouse_up = sounds_mouse_up, .close = options_close,
    .pauses_game = 1};

Screen *screen_sounds(Screen *parent) {
    SoundsData *d = xcalloc(1, sizeof *d);
    d->back = backref_from(parent);
    return screen_new(&SOUNDS_CLASS, d);
}

/* ================================================================== GuiControls */
typedef struct { int is_category; const char *category; int key; } KeyRow;

typedef struct {
    Widgets ws;
    ScrollList list;
    KeyRow rows[KB_MAX * 2];
    int nrows;
    int max_label_width;
    int binding;            /* KeyBindId being changed or -1 */
    Button change_btn[KB_MAX], reset_btn[KB_MAX];
    BackRef back;
} ControlsData;

static int category_order(const char *c) { return options_key_category_order(c); }

static int keybind_cmp(const void *a, const void *b) {
    const KeyBinding *x = &g_options.keys[*(const int *)a], *y = &g_options.keys[*(const int *)b];
    int ca = category_order(x->category), cb = category_order(y->category);
    if (x->category && y->category && !strcmp(x->category, y->category)) {
        char da[256];
        snprintf(da, sizeof da, "%s", i18n(x->name));
        return strcmp(da, i18n(y->name));
    }
    return ca < cb ? -1 : ca > cb ? 1 : 0;
}

static int key_conflicts(int k) {
    int code = g_options.keys[k].code;
    if (code == 0) return 0;
    for (int i = 0; i < g_options.key_count; i++) if (i != k && g_options.keys[i].code == code) return 1;
    return 0;
}

static void controls_draw_entry(ScrollList *l, int index, int x, int y, int w, int h, int mx, int my, int hovered) {
    (void)w; (void)hovered;
    ControlsData *d = l->ctx;
    KeyRow *r = &d->rows[index];
    if (r->is_category) {
        const char *label = i18n(r->category);
        font_draw(label, (float)(g_game.scaled_width / 2 - font_width(label) / 2), (float)(y + h - FONT_HEIGHT - 1), 0xFFFFFF);
        return;
    }
    int k = r->key;
    KeyBinding *kb = &g_options.keys[k];
    font_draw(i18n(kb->name), (float)(x + 90 - d->max_label_width), (float)(y + h / 2 - FONT_HEIGHT / 2), 0xFFFFFF);
    Button *reset = &d->reset_btn[k], *change = &d->change_btn[k];
    reset->x = x + 190;
    reset->y = y;
    reset->enabled = kb->code != kb->default_code;
    button_draw(reset, mx, my);
    change->x = x + 105;
    change->y = y;
    const char *name = key_display_name(kb->code);
    if (d->binding == k) snprintf(change->label, sizeof change->label, STR_ESCAPE "f> " STR_ESCAPE "e%s" STR_ESCAPE "f <", name);
    else if (key_conflicts(k)) snprintf(change->label, sizeof change->label, STR_ESCAPE "c%s", name);
    else snprintf(change->label, sizeof change->label, "%s", name);
    button_draw(change, mx, my);
}

static void controls_init(Screen *s, Game *g) {
    (void)g;
    ControlsData *d = s->data;
    float amount = d->list.amount;
    sl_init(&d->list, s->width + 45, s->height, 63, s->height - 32, 20, 220 + 32, (s->width + 45) / 2 + 124 + 15);
    d->list.amount = amount;
    d->list.ctx = d;
    d->list.draw_entry = controls_draw_entry;
    int order[KB_MAX], nkeys = g_options.key_count;
    for (int i = 0; i < nkeys; i++) order[i] = i;
    qsort(order, (size_t)nkeys, sizeof(int), keybind_cmp);
    d->nrows = 0;
    d->max_label_width = 0;
    const char *cat = NULL;
    for (int i = 0; i < nkeys; i++) {
        KeyBinding *kb = &g_options.keys[order[i]];
        if (!cat || strcmp(cat, kb->category)) {
            cat = kb->category;
            d->rows[d->nrows].is_category = 1;
            d->rows[d->nrows++].category = cat;
        }
        int wdt = font_width(i18n(kb->name));
        if (wdt > d->max_label_width) d->max_label_width = wdt;
        d->rows[d->nrows].is_category = 0;
        d->rows[d->nrows++].key = order[i];
        button_init(&d->change_btn[order[i]], 0, 0, 0, 75, 20, i18n(kb->name));
        button_init(&d->reset_btn[order[i]], 0, 0, 0, 50, 20, i18n("controls.reset"));
    }
    d->list.size = d->nrows;
    Widgets *ws = &d->ws;
    ws->n = 0;
    ws->selected = -1;
    w_add(ws, W_BUTTON, 200, s->width / 2 - 155 + 160, s->height - 29, 150, 20, i18n("gui.done"));
    w_add(ws, W_BUTTON, 201, s->width / 2 - 155, s->height - 29, 150, 20, i18n("controls.resetAll"));
    static const int OPTS_ARR[4] = {OPT_INVERT_MOUSE, OPT_SENSITIVITY, OPT_TOUCHSCREEN, OPT_AUTO_JUMP};
    for (int n = 0; n < 4; n++) w_option(ws, OPTS_ARR[n], s->width / 2 - 155 + n % 2 * 160, 18 + 24 * (n >> 1));
}

static void controls_draw(Screen *s, Game *g, int mx, int my, float partial) {
    (void)partial;
    ControlsData *d = s->data;
    gui_draw_default_background(g);
    sl_draw(&d->list, g, mx, my);
    font_draw_centered(i18n("controls.title"), s->width / 2, 8, 0xFFFFFF);
    int any = 0;
    for (int i = 0; i < g_options.key_count; i++) if (g_options.keys[i].code != g_options.keys[i].default_code) any = 1;
    Widget *reset = w_find(&d->ws, 201);
    if (reset) reset->s.b.enabled = any;
    ws_draw(g, &d->ws, mx, my);
}

static void controls_action(Screen *s, Game *g, Widget *wd) {   /* GuiControls.actionPerformed */
    ControlsData *d = s->data;
    if (wd->s.b.id == 200) {
        BackRef back = d->back;
        gui_save_options(g);
        game_display_screen(g, backref_screen(back));
    } else if (wd->s.b.id == 201) {
        for (int i = 0; i < g_options.key_count; i++) g_options.keys[i].code = g_options.keys[i].default_code;
    } else if (wd->kind == W_OPTION) {
        opt_cycle(g, wd->opt);
        opt_label(wd->opt, wd->s.b.label, sizeof wd->s.b.label);
    }
}

static void controls_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    ControlsData *d = s->data;
    /* GuiControls.mouseClicked: a key being bound, or a press its key list took, returns before super.mouseClicked
     * - [forgegui4] no button of the list is pressed, the mods' neither */
    if (d->binding >= 0) {
        g_options.keys[d->binding].code = -100 + button;
        d->binding = -1;
        screen_press_consumed();
        return;
    }
    if (button == 0) {
        ScrollList *l = &d->list;
        l->mouse_x = x;
        if (sl_mouse_in_bounds(l, y)) {
            int idx = sl_index_at(l, x, y);
            if (idx >= 0 && !d->rows[idx].is_category) {
                int k = d->rows[idx].key;
                int ey = sl_entry_y(l, idx), ex = sl_entry_x(l);
                Button *change = &d->change_btn[k], *reset = &d->reset_btn[k];
                change->x = ex + 105; change->y = ey;
                reset->x = ex + 190; reset->y = ey;
                reset->enabled = g_options.keys[k].code != g_options.keys[k].default_code;
                if (button_hit(change, x, y)) { d->binding = k; l->enabled = 0; screen_press_consumed(); return; }
                if (button_hit(reset, x, y)) {
                    g_options.keys[k].code = g_options.keys[k].default_code;
                    l->enabled = 0;
                    screen_press_consumed();
                    return;
                }
            }
        }
    }
    ws_press(g, &d->ws, x, y, button, controls_action);
}

static void controls_mouse_up(Screen *s, Game *g, int x, int y, int button) {
    (void)g; (void)x; (void)y;
    ControlsData *d = s->data;
    if (button == 0) d->list.enabled = 1;
    ws_release(&d->ws, button);
}

static void controls_key(Screen *s, Game *g, int key, uint32_t chr) {
    ControlsData *d = s->data;
    if (d->binding >= 0) {
        if (key == KEY_ESCAPE) g_options.keys[d->binding].code = 0;
        else if (key != 0) g_options.keys[d->binding].code = key;
        else if (chr > 0) g_options.keys[d->binding].code = (int)chr + 256;
        d->binding = -1;
        return;
    }
    if (key == KEY_ESCAPE) {
        gui_save_options(g);
        game_display_screen(g, NULL);
    }
}

static void controls_wheel(Screen *s, Game *g, int delta) { (void)g; sl_wheel(&((ControlsData *)s->data)->list, delta); }

static void controls_closed(Screen *s, Game *g) { (void)s; gui_save_options(g); }

static void controls_close(Screen *s, Game *g) {
    (void)g;
    free(s->data);
    s->data = NULL;
}

const ScreenClass CONTROLS_CLASS = {.name = "GuiControls", .init = controls_init, .draw = controls_draw,
    .key = controls_key, .mouse_down = controls_mouse_down, .mouse_up = controls_mouse_up, .wheel = controls_wheel,
    .close = controls_close, .pauses_game = 1, .closed = controls_closed};

Screen *screen_controls(Screen *parent) {
    ControlsData *d = xcalloc(1, sizeof *d);
    d->binding = -1;
    d->back = backref_from(parent);
    return screen_new(&CONTROLS_CLASS, d);
}

/* ================================================================== GuiLanguage
 * LanguageManager.parseLanguageMetadata: the "language" sections of the default pack.mcmeta (the asset index copy)
 * and of each selected resource pack, the first definition of a code winning; GuiLanguage lists them sorted by code
 * (Language.compareTo) as "name (region)". The list follows the resource stack (rebuilt when it changes). */
typedef struct { char code[24], name[64], region[64]; int bidirectional; } LangEntry;

static LangEntry *g_langs;
static int g_lang_count, g_langs_gen = -1;

static void lang_add(const char *code, const char *name, const char *region, int bidirectional) {
    for (int i = 0; i < g_lang_count; i++) if (!strcmp(g_langs[i].code, code)) return;
    g_langs = xrealloc(g_langs, sizeof(LangEntry) * (size_t)(g_lang_count + 1));
    LangEntry *e = &g_langs[g_lang_count++];
    snprintf(e->code, sizeof e->code, "%s", code);
    snprintf(e->name, sizeof e->name, "%s", name);
    snprintf(e->region, sizeof e->region, "%s", region);
    e->bidirectional = bidirectional;
}

static int lang_cmp(const void *a, const void *b) { return strcmp(((const LangEntry *)a)->code, ((const LangEntry *)b)->code); }

static void langs_load(void) {
    if (g_langs_gen == assets_generation()) return;
    g_langs_gen = assets_generation();
    free(g_langs);
    g_langs = NULL;
    g_lang_count = 0;
    size_t len;
    uint8_t *txt = assets_load_index_object("pack.mcmeta", &len);
    JVal *j = txt ? json_parse((const char *)txt) : NULL;
    free(txt);
    JVal *l = j ? json_get(j, "language") : NULL;
    for (int i = 0; l && l->type == J_OBJ && i < l->count; i++)
        if (l->items[i] && l->items[i]->type == J_OBJ)
            lang_add(l->keys[i], json_str(l->items[i], "name", ""), json_str(l->items[i], "region", ""),
                     json_bool(l->items[i], "bidirectional", 0));
    json_free(j);
    for (int p = 0; p < assets_active_pack_count(); p++) {
        const AssetPack *pk = assets_active_pack_at(p);
        for (int i = 0; i < pk->language_count; i++)
            lang_add(pk->languages[i].code, pk->languages[i].name, pk->languages[i].region, pk->languages[i].bidirectional);
    }
    if (g_lang_count > 1) qsort(g_langs, (size_t)g_lang_count, sizeof(LangEntry), lang_cmp);
}

typedef struct { Widgets ws; ScrollList list; BackRef back; } LanguageData;

/* LanguageManager.isCurrentLanguageBidirectional: the current language's metadata, en_us's when the code is unknown */
int gui_language_bidirectional(const char *code) {
    langs_load();
    for (int i = 0; i < g_lang_count; i++) if (!strcmp(g_langs[i].code, code)) return g_langs[i].bidirectional;
    for (int i = 0; i < g_lang_count; i++) if (!strcmp(g_langs[i].code, "en_us")) return g_langs[i].bidirectional;
    return 0;
}

static void language_draw_entry(ScrollList *l, int index, int x, int y, int w, int h, int mx, int my, int hovered) {
    (void)l; (void)x; (void)w; (void)h; (void)mx; (void)my; (void)hovered;
    char line[160];
    const LangEntry *e = &g_langs[index];
    snprintf(line, sizeof line, "%s (%s)", e->name, e->region);   /* Language.toString */
    /* GuiLanguage.List.drawSlot: every name is drawn with the bidi flag on (Arabic and Hebrew names read right), then
     * the flag goes back to the current language's */
    font_set_bidi(1);
    font_draw_centered(line, g_game.scaled_width / 2, y + 1, 0xFFFFFF);
    font_set_bidi(gui_language_bidirectional(g_options.lang));
}

static void language_init(Screen *s, Game *g) {
    (void)g;
    LanguageData *d = s->data;
    langs_load();
    Widgets *ws = &d->ws;
    ws->n = 0;
    ws->selected = -1;
    w_option(ws, OPT_FORCE_UNICODE_FONT, s->width / 2 - 155, s->height - 38)->s.b.id = 100;   /* GuiOptionButton(100, ...) */
    w_add(ws, W_BUTTON, 6, s->width / 2 - 155 + 160, s->height - 38, 150, 20, i18n("gui.done"));
    float amount = d->list.amount;
    sl_init(&d->list, s->width, s->height, 32, s->height - 65 + 4, 18, 220, s->width / 2 + 124);
    d->list.amount = amount;
    d->list.ctx = d;
    d->list.draw_entry = language_draw_entry;
    d->list.size = g_lang_count;
    d->list.selected = -1;
    for (int i = 0; i < g_lang_count; i++) if (!strcmp(g_langs[i].code, g_options.lang)) d->list.selected = i;
}

static void language_draw(Screen *s, Game *g, int mx, int my, float partial) {
    (void)partial;
    LanguageData *d = s->data;
    gui_draw_default_background(g);
    sl_draw(&d->list, g, mx, my);
    font_draw_centered(i18n("options.language"), s->width / 2, 16, 0xFFFFFF);
    char warn[256];
    snprintf(warn, sizeof warn, "(%s)", i18n_fmt("options.languageWarning"));
    font_draw_centered(warn, s->width / 2, s->height - 56, 0x808080);
    ws_draw(g, &d->ws, mx, my);
}

static void language_action(Screen *s, Game *g, Widget *wd) {   /* GuiLanguage.actionPerformed */
    LanguageData *d = s->data;
    if (wd->kind == W_OPTION) {
        opt_cycle(g, wd->opt);
        opt_label(wd->opt, wd->s.b.label, sizeof wd->s.b.label);
        recompute_scaled(g);
        s->width = g->scaled_width;
        s->height = g->scaled_height;
        language_init(s, g);
        return;
    }
    if (wd->s.b.id == 6) {
        BackRef back = d->back;
        gui_save_options(g);
        game_display_screen(g, backref_screen(back));
    }
}

/* GuiLanguage.handleMouseInput: super.handleMouseInput (mouseClicked: the loop over buttonList), then the list's
 * handleMouseInput - [forgegui5] in that order, the list whatever the loop did */
static void language_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    LanguageData *d = s->data;
    ScrollList *l = &d->list;
    if (ws_press(g, &d->ws, x, y, button, language_action) == 2) return;
    l->mouse_x = x;
    if (button == 0 && sl_mouse_in_bounds(l, y)) {
        int idx = sl_index_at(l, x, y);
        if (idx >= 0 && idx < g_lang_count) {
            l->enabled = 0;
            /* GuiLanguage.List.elementClicked (also for the language already chosen): the language is set, every
             * resource reloads, the font follows Minecraft.isUnicode, the options are saved */
            snprintf(g_options.lang, sizeof g_options.lang, "%s", g_langs[idx].code);
            game_refresh_resources(g);
            font_init(gui_is_unicode());
            font_set_bidi(gui_language_bidirectional(g_options.lang));   /* setBidiFlag(isCurrentLanguageBidirectional) */
            gui_save_options(g);
            recompute_scaled(g);
            s->width = g->scaled_width;
            s->height = g->scaled_height;
            language_init(s, g);   /* the new labels (and the layout for a changed unicode scale) */
        }
    }
}

static void language_mouse_up(Screen *s, Game *g, int x, int y, int button) {
    (void)g; (void)x; (void)y;
    LanguageData *d = s->data;
    if (button == 0) d->list.enabled = 1;
    ws_release(&d->ws, button);
}

static void language_wheel(Screen *s, Game *g, int delta) { (void)g; sl_wheel(&((LanguageData *)s->data)->list, delta); }

static const ScreenClass LANGUAGE_CLASS = {.name = "GuiLanguage", .init = language_init, .draw = language_draw,
    .key = options_key, .mouse_down = language_mouse_down, .mouse_up = language_mouse_up, .wheel = language_wheel,
    .close = options_close, .pauses_game = 1};

Screen *screen_language(Screen *parent) {
    LanguageData *d = xcalloc(1, sizeof *d);
    d->back = backref_from(parent);
    return screen_new(&LANGUAGE_CLASS, d);
}

/* ================================================================== ScreenChatOptions */
typedef struct { Widgets ws; BackRef back; } ChatOptData;

static const int CHAT_OPTION_LIST[] = {
    OPT_CHAT_VISIBILITY, OPT_CHAT_COLOR, OPT_CHAT_LINKS, OPT_CHAT_OPACITY, OPT_CHAT_LINKS_PROMPT, OPT_CHAT_SCALE,
    OPT_CHAT_HEIGHT_FOCUSED, OPT_CHAT_HEIGHT_UNFOCUSED, OPT_CHAT_WIDTH, OPT_REDUCED_DEBUG_INFO, OPT_NARRATOR
};

static void chat_options_init(Screen *s, Game *g) {
    (void)g;
    ChatOptData *d = s->data;
    Widgets *ws = &d->ws;
    ws->n = 0;
    ws->selected = -1;
    for (int n = 0; n < (int)(sizeof CHAT_OPTION_LIST / sizeof CHAT_OPTION_LIST[0]); n++) {
        Widget *wd = w_option(ws, CHAT_OPTION_LIST[n], s->width / 2 - 155 + n % 2 * 160, s->height / 6 + 24 * (n >> 1));
        /* ScreenChatOptions.initGui: the narrator button works only with a speech engine (NarratorChatListener.isActive) */
        if (CHAT_OPTION_LIST[n] == OPT_NARRATOR) wd->s.b.enabled = narrator_active();
    }
    w_add(ws, W_BUTTON, 200, s->width / 2 - 100, s->height / 6 + 144, 200, 20, i18n("gui.done"));
}

static void chat_options_draw(Screen *s, Game *g, int mx, int my, float partial) {
    (void)partial;
    ChatOptData *d = s->data;
    gui_draw_default_background(g);
    font_draw_centered(i18n("options.chat.title"), s->width / 2, 20, 0xFFFFFF);
    ws_draw(g, &d->ws, mx, my);
}

static void chat_options_action(Screen *s, Game *g, Widget *wd) {   /* ScreenChatOptions.actionPerformed */
    ChatOptData *d = s->data;
    if (wd->kind == W_OPTION) {
        opt_cycle(g, wd->opt);
        opt_label(wd->opt, wd->s.b.label, sizeof wd->s.b.label);
    } else if (wd->s.b.id == 200) {
        BackRef back = d->back;
        gui_save_options(g);
        game_display_screen(g, backref_screen(back));
    }
}

static void chat_options_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    ChatOptData *d = s->data;
    ws_press(g, &d->ws, x, y, button, chat_options_action);
}

static void chat_options_mouse_up(Screen *s, Game *g, int x, int y, int button) {
    (void)g; (void)x; (void)y;
    ws_release(&((ChatOptData *)s->data)->ws, button);
}

static const ScreenClass CHAT_OPTIONS_CLASS = {.name = "ScreenChatOptions", .init = chat_options_init,
    .draw = chat_options_draw, .key = options_key, .mouse_down = chat_options_mouse_down,
    .mouse_up = chat_options_mouse_up, .close = options_close, .pauses_game = 1};

Screen *screen_chat_options(Screen *parent) {
    ChatOptData *d = xcalloc(1, sizeof *d);
    d->back = backref_from(parent);
    return screen_new(&CHAT_OPTIONS_CLASS, d);
}

/* ================================================================== GuiCustomizeSkin
 * Skins are not downloaded by this client, so only the main hand affects what is drawn; the model part toggles are
 * still kept in options.txt (modelPart_*) so the vanilla launcher and this client agree. */
typedef struct { Widgets ws; BackRef back; } SkinData;

static const char *const SKIN_PARTS[7] = {"cape", "jacket", "left_sleeve", "right_sleeve", "left_pants_leg", "right_pants_leg", "hat"};

static void skin_part_label(int i, char *out, size_t n) {
    char key[64], opt[64];
    snprintf(key, sizeof key, "options.modelPart.%s", SKIN_PARTS[i]);
    snprintf(opt, sizeof opt, "modelPart_%s", SKIN_PARTS[i]);
    (void)opt;
    snprintf(out, n, "%s: %s", i18n(key), i18n(g_options.model_parts[i] ? "options.on" : "options.off"));
}

static void skin_init(Screen *s, Game *g) {
    (void)g;
    SkinData *d = s->data;
    Widgets *ws = &d->ws;
    ws->n = 0;
    ws->selected = -1;
    char label[128];
    int n = 0;
    for (; n < 7; n++) {
        skin_part_label(n, label, sizeof label);
        w_add(ws, W_BUTTON, n, s->width / 2 - 155 + n % 2 * 160, s->height / 6 + 24 * (n >> 1), 150, 20, label);
    }
    Widget *hand = w_option(ws, OPT_MAIN_HAND, s->width / 2 - 155 + n % 2 * 160, s->height / 6 + 24 * (n >> 1));
    hand->s.b.id = 199;   /* GuiOptionButton(199, ...) */
    hand->opt = OPT_MAIN_HAND;
    if (++n % 2 == 1) ++n;
    w_add(ws, W_BUTTON, 200, s->width / 2 - 100, s->height / 6 + 24 * (n >> 1), 200, 20, i18n("gui.done"));
}

static void skin_draw(Screen *s, Game *g, int mx, int my, float partial) {
    (void)partial;
    SkinData *d = s->data;
    gui_draw_default_background(g);
    font_draw_centered(i18n("options.skinCustomisation.title"), s->width / 2, 20, 0xFFFFFF);
    ws_draw(g, &d->ws, mx, my);
}

static void skin_action(Screen *s, Game *g, Widget *wd) {   /* GuiCustomizeSkin.actionPerformed */
    SkinData *d = s->data;
    int id = wd->s.b.id;
    if (id >= 0 && id < 7) {
        g_options.model_parts[id] = !g_options.model_parts[id];   /* GameSettings.switchModelPartEnabled */
        skin_part_label(id, wd->s.b.label, sizeof wd->s.b.label);
        if (g->player) net_send_client_settings();               /* ... sendSettingsToServer (no save until Done) */
    } else if (id == 199) {
        opt_cycle(g, OPT_MAIN_HAND);
        opt_label(OPT_MAIN_HAND, wd->s.b.label, sizeof wd->s.b.label);
    } else if (id == 200) {
        BackRef back = d->back;
        gui_save_options(g);
        game_display_screen(g, backref_screen(back));
    }
}

static void skin_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    SkinData *d = s->data;
    ws_press(g, &d->ws, x, y, button, skin_action);
}

static void skin_mouse_up(Screen *s, Game *g, int x, int y, int button) {
    (void)g; (void)x; (void)y;
    ws_release(&((SkinData *)s->data)->ws, button);
}

static const ScreenClass SKIN_CLASS = {.name = "GuiCustomizeSkin", .init = skin_init, .draw = skin_draw,
    .key = options_key, .mouse_down = skin_mouse_down, .mouse_up = skin_mouse_up, .close = options_close,
    .pauses_game = 1};

Screen *screen_skin_customisation(Screen *parent) {
    SkinData *d = xcalloc(1, sizeof *d);
    d->back = backref_from(parent);
    return screen_new(&SKIN_CLASS, d);
}

/* ================================================================== GuiSnooper
 * The "Snooper Settings" screen: the description, the values the usage snooper would report (a TreeMap of
 * Snooper.getCurrentStats, trimmed to width - 220) and the "Allow Snooper" toggle kept in options.txt. This client
 * never sends anything (vanilla posted the map to snoop.minecraft.net every 15 minutes while enabled); the list holds
 * the client values that exist without a Java VM. */
#define SNOOP_MAX 48
typedef struct {
    Widgets ws;
    BackRef back;
    ScrollList list;
    char keys[SNOOP_MAX][64], values[SNOOP_MAX][256];
    int count;
    char desc[2048];
} SnooperData;

static char g_snooper_token[40];   /* Snooper.uniqueID: a random UUID per client run */

static void snoop_add(SnooperData *d, const char *key, const char *value, int width) {
    if (d->count >= SNOOP_MAX) return;
    snprintf(d->keys[d->count], sizeof d->keys[0], "%s", key);
    font_trim(value ? value : "", width - 220, d->values[d->count], sizeof d->values[0]);
    d->count++;
}

static int snoop_cmp(const void *a, const void *b) { return strcmp((const char *)a, (const char *)b); }

static void snooper_draw_entry(ScrollList *l, int index, int x, int y, int w, int h, int mx, int my, int hovered) {
    (void)x; (void)w; (void)h; (void)mx; (void)my; (void)hovered;
    SnooperData *d = l->ctx;
    font_draw(d->keys[index], 10.0f, (float)y, 0xFFFFFFFFu);
    font_draw(d->values[index], 230.0f, (float)y, 0xFFFFFFFFu);
}

static void snooper_init(Screen *s, Game *g) {
    SnooperData *d = s->data;
    Widgets *ws = &d->ws;
    ws->n = 0;
    ws->selected = -1;
    font_wrap(i18n("options.snooper.desc"), s->width - 30, d->desc, sizeof d->desc);
    char label[128];
    opt_label(OPT_SNOOPER_ENABLED, label, sizeof label);
    Widget *t = w_add(ws, W_OPTION, 1, s->width / 2 - 152, s->height - 30, 150, 20, label);
    t->opt = OPT_SNOOPER_ENABLED;
    w_add(ws, W_BUTTON, 2, s->width / 2 + 2, s->height - 30, 150, 20, i18n("gui.done"));
    if (!g_snooper_token[0]) {
        JRandom r;
        jr_seed(&r, (int64_t)(plat_time() * 1e9));
        uint32_t v[4];
        for (int i = 0; i < 4; i++) v[i] = (uint32_t)jr_next_int(&r);
        v[1] = (v[1] & 0xFFFF0FFFu) | 0x4000u;           /* version 4 */
        v[2] = (v[2] & 0x3FFFFFFFu) | 0x80000000u;       /* IETF variant */
        snprintf(g_snooper_token, sizeof g_snooper_token, "%08x-%04x-%04x-%04x-%04x%08x", v[0], v[1] >> 16, v[1] & 0xFFFF,
                 v[2] >> 16, v[2] & 0xFFFF, v[3]);
    }
    /* Minecraft.addServerStatsToSnooper / addServerTypeToSnooper and Snooper.addOSData */
    d->count = 0;
    char buf[256];
    int w = s->width;
    snprintf(buf, sizeof buf, "%d", g->fps);
    snoop_add(d, "fps", buf, w);
    snoop_add(d, "vsync_enabled", g_options.vsync ? "true" : "false", w);
    snoop_add(d, "display_type", g_options.fullscreen ? "fullscreen" : "windowed", w);
    /* Minecraft.getCurrentAction: an integrated server runs (single player, over the loopback) or a server is joined */
    snoop_add(d, "current_action", !g->world ? "out_of_game" : !net_is_local() ? "multiplayer" :
                                   server_lan_public() ? "hosting_lan" : "singleplayer", w);
    snoop_add(d, "language", g_options.lang[0] ? g_options.lang : "en_us", w);
    snoop_add(d, "endianness", "little", w);
    snoop_add(d, "subtitles", g_options.show_subtitles ? "true" : "false", w);
    snoop_add(d, "touch", g_options.touchscreen ? "touch" : "mouse", w);
    snprintf(buf, sizeof buf, "%d", g_options.resource_pack_count);
    snoop_add(d, "resource_packs", buf, w);
    for (int i = 0; i < g_options.resource_pack_count && i < 16; i++) {
        char k[32];
        snprintf(k, sizeof k, "resource_pack[%d]", i);
        snoop_add(d, k, g_options.resource_packs[i], w);
    }
    const char *glv = (const char *)glGetString(GL_VERSION), *glvend = (const char *)glGetString(GL_VENDOR);
    snoop_add(d, "opengl_version", glv ? glv : "", w);
    snoop_add(d, "opengl_vendor", glvend ? glvend : "", w);
    snoop_add(d, "client_brand", "vanilla", w);
    snoop_add(d, "launched_version", "1.12.2", w);
    GLint maxtex = 0;
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxtex);
    snprintf(buf, sizeof buf, "%d", (int)maxtex);
    snoop_add(d, "gl_max_texture_size", buf, w);
    snoop_add(d, "snooper_token", g_snooper_token, w);
#if defined(_WIN32)
    snoop_add(d, "os_name", "Windows", w);
#elif defined(__OpenBSD__)
    snoop_add(d, "os_name", "OpenBSD", w);
#else
    snoop_add(d, "os_name", "Linux", w);
#endif
    /* Java's os.arch for this build's architecture */
#if defined(__x86_64__) || defined(_M_X64)
    snoop_add(d, "os_architecture", "amd64", w);
#elif defined(__aarch64__) || defined(_M_ARM64)
    snoop_add(d, "os_architecture", "aarch64", w);
#elif defined(__riscv) && defined(__riscv_xlen) && __riscv_xlen == 64
    snoop_add(d, "os_architecture", "riscv64", w);
#else
    snoop_add(d, "os_architecture", sizeof(void *) == 8 ? "amd64" : "x86", w);
#endif
    snoop_add(d, "version", "1.12.2", w);
    snoop_add(d, "jvm_args", "0", w);
    /* the TreeMap orders the keys; keys and values are separate arrays, so sort (key, value) rows together */
    struct { char k[64]; char v[256]; } rows[SNOOP_MAX];
    for (int i = 0; i < d->count; i++) { memcpy(rows[i].k, d->keys[i], 64); memcpy(rows[i].v, d->values[i], 256); }
    qsort(rows, (size_t)d->count, sizeof rows[0], snoop_cmp);
    /* "C " marks the client's snooper while an integrated server runs (whose own "S " entries are not listed) */
    int integrated = net_is_local();
    for (int i = 0; i < d->count; i++) {
        snprintf(d->keys[i], sizeof d->keys[0], "%s%s", integrated ? "C " : "", rows[i].k);
        memcpy(d->values[i], rows[i].v, 256);
    }
    float amount = d->list.amount;
    sl_init(&d->list, s->width, s->height, 80, s->height - 40, FONT_HEIGHT + 1, 220, s->width - 10);
    d->list.amount = amount;
    d->list.size = d->count;
    d->list.ctx = d;
    d->list.show_selection_box = 0;
    d->list.draw_entry = snooper_draw_entry;
}

static void snooper_draw(Screen *s, Game *g, int mx, int my, float partial) {
    (void)partial;
    SnooperData *d = s->data;
    gui_draw_default_background(g);
    sl_draw(&d->list, g, mx, my);
    font_draw_centered(i18n("options.snooper.title"), s->width / 2, 8, 0xFFFFFF);
    int y = 22;
    char desc[2048];
    snprintf(desc, sizeof desc, "%s", d->desc);
    for (char *line = desc; line && *line;) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        font_draw_centered(line, s->width / 2, y, 0x808080);
        y += FONT_HEIGHT;
        line = nl ? nl + 1 : NULL;
    }
    ws_draw(g, &d->ws, mx, my);
}

static void snooper_action(Screen *s, Game *g, Widget *wd) {   /* GuiSnooper.actionPerformed */
    SnooperData *d = s->data;
    if (wd->s.b.id == 2) {
        BackRef back = d->back;
        gui_save_options(g);
        game_display_screen(g, backref_screen(back));
    } else if (wd->s.b.id == 1) {
        g_options.snooper_enabled = !g_options.snooper_enabled;   /* setOptionValue(SNOOPER_ENABLED, 1): no save */
        opt_label(OPT_SNOOPER_ENABLED, wd->s.b.label, sizeof wd->s.b.label);
    }
}

static void snooper_mouse_down(Screen *s, Game *g, int x, int y, int button) {
    SnooperData *d = s->data;
    ws_press(g, &d->ws, x, y, button, snooper_action);
}

static void snooper_mouse_up(Screen *s, Game *g, int x, int y, int button) {
    (void)g; (void)x; (void)y;
    ws_release(&((SnooperData *)s->data)->ws, button);
}

static void snooper_wheel(Screen *s, Game *g, int delta) { (void)g; sl_wheel(&((SnooperData *)s->data)->list, delta); }

/* GuiScreen.keyTyped: ESC closes to the game without saving */
static void snooper_key(Screen *s, Game *g, int key, uint32_t chr) {
    (void)s; (void)chr;
    if (key == KEY_ESCAPE) game_display_screen(g, NULL);
}

static const ScreenClass SNOOPER_CLASS = {.name = "GuiSnooper", .init = snooper_init, .draw = snooper_draw,
    .key = snooper_key, .mouse_down = snooper_mouse_down, .mouse_up = snooper_mouse_up, .wheel = snooper_wheel,
    .close = options_close, .pauses_game = 1};

Screen *screen_snooper(Screen *parent) {
    SnooperData *d = xcalloc(1, sizeof *d);
    d->back = backref_from(parent);
    return screen_new(&SNOOPER_CLASS, d);
}
