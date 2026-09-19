/* options.h - GameSettings (options.txt) and KeyBinding state. */
#ifndef SC_OPTIONS_H
#define SC_OPTIONS_H

typedef enum {
    KB_ATTACK, KB_USE, KB_FORWARD, KB_LEFT, KB_BACK, KB_RIGHT, KB_JUMP, KB_SNEAK, KB_SPRINT, KB_DROP, KB_INVENTORY,
    KB_CHAT, KB_PLAYERLIST, KB_PICK_ITEM, KB_COMMAND, KB_SCREENSHOT, KB_TOGGLE_PERSPECTIVE, KB_SMOOTH_CAMERA,
    KB_FULLSCREEN, KB_SPECTATOR_OUTLINES, KB_SWAP_HANDS, KB_SAVE_TOOLBAR, KB_LOAD_TOOLBAR, KB_ADVANCEMENTS,
    KB_HOTBAR_1, KB_HOTBAR_2, KB_HOTBAR_3, KB_HOTBAR_4, KB_HOTBAR_5, KB_HOTBAR_6, KB_HOTBAR_7, KB_HOTBAR_8, KB_HOTBAR_9,
    KB_COUNT
} KeyBindId;

typedef struct KeyBinding {
    const char *name;       /* "key.forward" */
    const char *category;   /* "key.categories.movement" */
    int default_code;
    int code;               /* LWJGL key code, or mouse button - 100 (attack -100, use -99, pick -98) */
    int pressed;            /* currently held */
    int press_time;         /* pending presses (KeyBinding.isPressed consumes one) */
} KeyBinding;

typedef struct Options {
    int invert_mouse;
    float mouse_sensitivity;
    float fov;              /* 0..1 slider value; actual = 70 + fov*40 */
    float gamma;
    int render_distance;
    int gui_scale;
    int particles;          /* 0 all, 1 decreased, 2 minimal */
    int bob_view;
    int max_fps;
    int difficulty;
    int fancy_graphics;
    int ao;                 /* 0 off, 1 min, 2 max */
    int render_clouds;      /* 0 off, 1 fast, 2 fancy (options.txt: true/false/fast) */
    char lang[16];
    int chat_visibility;
    int chat_colors, chat_links, chat_links_prompt;
    float chat_opacity, chat_height_focused, chat_height_unfocused, chat_scale, chat_width;
    int fullscreen, vsync, advanced_tooltips, pause_on_lost_focus, held_item_tooltips;
    int mipmap_levels;
    int force_unicode_font, reduced_debug_info, entity_shadows, main_hand_right, attack_indicator;
    int show_subtitles, auto_jump;
    int hide_server_address;   /* GameSettings.hideServerAddress (options.txt only; the LAN list hides addresses) */
    float sound_volume[10];
    int third_person_view;  /* not saved */
    int show_debug_info, hide_gui, smooth_camera;
    char extra[8192];       /* unknown lines preserved verbatim */
    KeyBinding keys[KB_COUNT];
} Options;

extern Options g_options;

void options_defaults(Options *o);
void options_load(Options *o, const char *path);
void options_save(const Options *o, const char *path);
float options_fov_degrees(const Options *o);
/* KeyBinding.onTick / setKeyBindState */
void keys_on_press(Options *o, int code);
void keys_set_state(Options *o, int code, int down);
int  key_is_pressed(Options *o, KeyBindId k);   /* consumes one press */
int  key_is_down(const Options *o, KeyBindId k);
void keys_unpress_all(Options *o);
const char *key_display_name(int code);

#endif
