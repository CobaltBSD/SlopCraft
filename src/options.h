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

/* the vanilla bindings, then the ones mods register (options_key_add): Forge's ClientRegistry.registerKeyBinding
 * and the Lua API's sc.keys.register */
#define KB_MAX (KB_COUNT + 128)

#define OPT_MAX_PACKS 64

/* TutorialSteps, in enum order */
enum { TUTORIAL_MOVEMENT, TUTORIAL_FIND_TREE, TUTORIAL_PUNCH_TREE, TUTORIAL_OPEN_INVENTORY, TUTORIAL_CRAFT_PLANKS,
       TUTORIAL_NONE };
extern const char *const TUTORIAL_STEP_NAMES[6];
extern const char *const MODEL_PART_NAMES[7];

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
    /* the remaining GameSettings fields, saved in vanilla's order (saveOptions) */
    float saturation;
    int anaglyph, fbo_enable, snooper_enabled, use_vbo, touchscreen, override_width, override_height;
    int use_native_transport, realms_notifications, enable_weak_attacks;
    int narrator;              /* GameSettings.narrator: 0 off, 1 all, 2 chat, 3 system */
    int tutorial_step;         /* TutorialSteps ordinal: 0 movement .. 4 craft_planks, 5 none */
    int model_parts[7];        /* EnumPlayerModelParts: cape, jacket, left_sleeve, right_sleeve, left_pants_leg,
                                  right_pants_leg, hat */
    char last_server[512];
    /* resourcePacks / incompatibleResourcePacks: pack file names, bottom of the stack first (JSON lists in
     * options.txt) */
    char resource_packs[OPT_MAX_PACKS][256];
    int resource_pack_count;
    char incompatible_packs[OPT_MAX_PACKS][256];
    int incompatible_pack_count;
    /* SlopCraft's own (memprofile.h): 0 low, 1 balanced (the default), 2 high. Saved as slopcraftMemoryProfile after
     * vanilla's lines, and only when it is not balanced; vanilla ignores the line and does not write it back. */
    int memory_profile;
    int third_person_view;  /* not saved */
    int show_debug_info, hide_gui, smooth_camera;
    int show_debug_profiler_chart, show_lagometer;   /* Shift+F3 / Alt+F3; not saved */
    KeyBinding keys[KB_MAX];
    int key_count;             /* KB_COUNT + the mods' bindings */
} Options;

extern Options g_options;

/* The render distance's maximum, in chunks: vanilla's 32 (GameSettings.Options.RENDER_DISTANCE's valueMax on a 64-bit
 * JVM) unless a mod has raised it (sc.view.set_max_distance, src/mod_lua_view.c) - up to OPT_VIEW_MAX_LIMIT, never
 * below 32. It bounds the Video Settings slider, F3+F, options.txt's renderDistance and the view distance the
 * integrated server takes from the client (server_net.c, server_chunks.c). g_view_wanted is renderDistance as the
 * file had it (2..OPT_VIEW_MAX_LIMIT) until a raised maximum has let it in. options_set_view_max sets the maximum
 * (n clamped to 32..OPT_VIEW_MAX_LIMIT) and moves o->render_distance into it: raised to what the file asked for,
 * lowered to the maximum; 1 when the distance changed (the caller tells the renderer, on the client's thread). */
#define OPT_VIEW_VANILLA_MAX 32
#define OPT_VIEW_MAX_LIMIT 128
extern int g_view_max;
extern int g_view_wanted;
int  options_set_view_max(struct Options *o, int n);
/* sc.view.set_distance: the render distance itself, held to 2..g_view_max; 1 when it changed */
int  options_set_view_distance(struct Options *o, int n);
/* Set by the two above from whatever thread a mod's code runs on; the client's frame (game.c) takes it, tells the
 * renderer the distance changed and clears it. */
extern volatile int g_view_pending;
/* The integrated server's simulation distance (sc.view.set_simulation_distance, 3..32, default 32): a chunk of a
 * player's view farther than this from every player watching it is generated or read, sent, and let go again
 * rather than held and ticked (server_chunks.c). Only a view past it - a maximum a mod raised - has such chunks. */
extern int g_view_sim;

void options_defaults(Options *o);
void options_load(Options *o, const char *path);
void options_save(const Options *o, const char *path);
/* [fgmisc] saveOptions' text (malloc'd), and one "key:value" line applied as loadOptions applies it (1: a key of
 * vanilla's) - the Forge layer's GameSettings reads and writes the engine's options through them */
char *options_text(const Options *o);
int  options_set(Options *o, const char *key, const char *value);
float options_fov_degrees(const Options *o);
/* Float.toString (e.g. 1.0, 0.44366196, 1.0E-4) */
void options_java_float(float f, char *out, int n);
/* Gson.toJson(List<String>) with Gson's default HTML-safe escaping, e.g. ["a.zip","b=c"] */
void options_json_list(char (*items)[256], int count, char *out, int n);
/* KeyBinding.onTick / setKeyBindState. Vanilla's KeyBinding.HASH is an IntHashMap: one binding per key code, the
 * one resetKeyBindingArrayAndHash put last (KEYBIND_ARRAY's java.util.HashMap order), gets the press and the state.
 * With g_keys_forge set (the Forge layer is up, or a mod registered a binding) Forge's KeyBindingMap rules instead:
 * the press goes to the first binding of the key in that order whose KeyConflictContext is active (Forge makes 14 of
 * vanilla's IN_GAME, inactive while a screen is open: g_keys_in_gui), the state to every binding of the key. */
extern int g_keys_forge;
extern int g_keys_in_gui;
void keys_on_press(Options *o, int code);
void keys_set_state(Options *o, int code, int down);
/* the index of the binding a press of code goes to (-1 none): the rule above, for the tests */
int  keys_press_target(const Options *o, int code);
int  key_is_pressed(Options *o, KeyBindId k);   /* consumes one press */
int  key_is_down(const Options *o, KeyBindId k);
void keys_unpress_all(Options *o);
/* A mod's key binding: its translation key (the name options.txt saves it under, "key_<name>"), its category's
 * translation key (a new category is listed after vanilla's, in the order they first appear), and its default
 * LWJGL key code. owner says who registers it ("forge", "lua:<mod>"): the same owner registering a name again gets
 * the same index; a binding of the same name from anyone else (vanilla's included) is a binding of its own, as two
 * KeyBinding objects are, with a warning in the log - the two only share their line in options.txt. Returns its
 * index into o->keys, or -1 when full. A binding saved in options.txt before the mod registered it is picked up. */
int  options_key_add(Options *o, const char *name, const char *category, int default_code, const char *owner);
/* the category's place in the Controls screen: vanilla's seven first, then the mods' (0 = unknown) */
int  options_key_category_order(const char *category);
const char *key_display_name(int code);                /* GameSettings.getKeyDisplayString */
extern const char *(*options_translate)(const char *key);  /* I18n.format for the mouse button names (set by gui.c) */

#endif
