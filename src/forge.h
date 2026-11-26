/* forge.h - the optional Forge compatibility layer, as the rest of the client sees it.
 *
 * The layer is a compile-time option: only a build that defines FORGE (a build that found a JDK, or make FORGE=yes)
 * contains any of it, and such a build still starts, and plays, on a machine with no Java at all - the JVM is looked
 * for at run time and the game says one line and carries on when there is none. Without FORGE these are empty inline
 * functions, so the calls in game.c cost nothing and nothing new is linked in.
 *
 * What the layer does today is load Forge mods and run FML's lifecycle on them; what it does NOT do is give those
 * mods a working net.minecraft API, so a mod that registers blocks or items or draws anything finds its
 * registrations dropped. See docs/manual/ch/19-forge.tex before reading anything more into these calls. */
#ifndef SLOPCRAFT_FORGE_H
#define SLOPCRAFT_FORGE_H

#ifdef FORGE

/* The loading screen (src/gui_splash.c), before and while the mods load:
 *   forge_will_boot        forge_boot is going to start a JVM (settings, jars in mods/, a shim jar): FML's splash
 *   forge_shim_jar         the shim jar it found, "" when none (FML's anvil, assets/fml/textures/gui/forge.png, is in it)
 *   forge_memory           the JVM's Runtime.maxMemory / totalMemory / freeMemory (the splash's memory bar), from
 *                          any thread: one that is not the JVM's yet is attached to it
 *   forge_thread_detach    a thread other than the game's that called forge_memory (or ran a mod's Java code: the
 *                          integrated server's) leaves the JVM before it ends
 *   forge_set_splash_hooks ProgressManager.push / step / pop from the Java side (op 0 / 1 / 2: the push returns the
 *                          bar's handle), and a chance to redraw at every Java log line
 *   forge_loading_complete Loader.loadingComplete, once the engine has baked the models: FMLLoadCompleteEvent, and
 *                          FML's "Loading" bar is done */
int forge_will_boot(const char *root, const char *gamedir);
const char *forge_shim_jar(void);
int forge_memory(long long *max, long long *total, long long *free_bytes);
void forge_thread_detach(void);
void forge_set_splash_hooks(int (*progress)(int op, int bar, const char *text, int steps), void (*pump)(void));
void forge_loading_complete(void);

/* Starts the JVM (if there is anything to load), discovers <gamedir>/mods, constructs the mods and runs
 * construction, pre-initialisation and the registry events. Never fatal. Returns
 *
 *   >= 0   the number of mods loaded; 0 when the layer had nothing to do (no mods, or turned off)
 *   -1     there were mods to load but no Java: no JVM library anywhere, or one that would not start
 *   -2     Java ran and the layer failed anyway (no shim jar, a shim that does not match, a Java exception) */
int forge_boot(const char *root, const char *gamedir);

/* Makes forge_boot install the engine bridge (src/forge/forge_bridge.c) when the JVM is up: the client calls it
 * first; a program that links only the loader does not, and gets the loader without the bridge. */
void forge_bridge_register(void);

/* The rest of the lifecycle - init, inter-mod comms, post-init - after the resources are up (load complete is
 * forge_loading_complete's). */
void forge_finish_loading(void);

/* Saves and stops the Java side. Safe to call when forge_boot did nothing. */
void forge_shutdown(void);

/* The mods screen: forge_mod_count() lines of "modid\tname\tversion\tauthors\tdescription\turl\tstate\tfile". */
int forge_mod_count(void);
const char *forge_mod_line(int i);

/* Why a .jar in the mods directory was not loaded, or NULL when the layer had nothing to say. A .jar that
 * nobody loaded has to be visible where the player looks for their mods - the Mods screen - and not only in a
 * log warning, which is the other half of the report this answers. */
const char *forge_status(void);

/* A Forge mod's config screen (its @Mod guiFactory): whether it has one (open 0), or show it (open 1; 0 when it
 * could not be). */
int forge_mod_config(const char *modid, int open);

/* What FML would show instead of the main menu, or 0 lines: FMLClientHandler's errorToDisplay (GuiModsMissing when
 * a mod's required mods are not installed: no mod was loaded) or a registry that overflowed (FML's haltGame). Line 0
 * is the kind, "missing" or "severe"; the rest are ready to draw. Asked once the language is loaded. */
int forge_halt_report(const char *const **lines);

#else

static inline int forge_will_boot(const char *root, const char *gamedir) { (void)root; (void)gamedir; return 0; }
static inline const char *forge_shim_jar(void) { return ""; }
static inline int forge_memory(long long *max, long long *total, long long *free_bytes) {
    (void)max; (void)total; (void)free_bytes;
    return 0;
}
static inline void forge_thread_detach(void) {}
static inline void forge_set_splash_hooks(int (*progress)(int op, int bar, const char *text, int steps), void (*pump)(void)) {
    (void)progress; (void)pump;
}
static inline void forge_loading_complete(void) {}
static inline int forge_boot(const char *root, const char *gamedir) { (void)root; (void)gamedir; return 0; }
static inline void forge_bridge_register(void) {}
static inline void forge_finish_loading(void) {}
static inline void forge_shutdown(void) {}
static inline int forge_mod_count(void) { return 0; }
static inline const char *forge_mod_line(int i) { (void)i; return 0; }
static inline int forge_mod_config(const char *modid, int open) { (void)modid; (void)open; return 0; }
static inline int forge_halt_report(const char *const **lines) { (void)lines; return 0; }
static inline const char *forge_status(void) {
    return "this build has no Forge layer, so .jar mods are ignored - rebuild with \"make FORGE=yes\" (needs a JDK)";
}

#endif /* FORGE */

#endif
