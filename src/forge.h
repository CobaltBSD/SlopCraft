/* forge.h - the optional Forge compatibility layer, as the rest of the client sees it.
 *
 * The layer is a compile-time option: only a build that defines FORGE (make forge) contains any of it, and such a
 * build still starts, and plays, on a machine with no Java at all - the JVM is looked for at run time and the game
 * says one line and carries on when there is none. Without FORGE these are empty inline functions, so the calls in
 * game.c cost nothing and nothing new is linked in.
 *
 * What the layer does today is load Forge mods and run FML's lifecycle on them; what it does NOT do is give those
 * mods a working net.minecraft API, so a mod that registers blocks or items or draws anything finds its
 * registrations dropped. See docs/manual/ch/19-forge.tex before reading anything more into these calls. */
#ifndef SLOPCRAFT_FORGE_H
#define SLOPCRAFT_FORGE_H

#ifdef FORGE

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

/* The rest of the lifecycle - init, inter-mod comms, post-init, load complete - after the resources are up. */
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

#else

static inline int forge_boot(const char *root, const char *gamedir) { (void)root; (void)gamedir; return 0; }
static inline void forge_bridge_register(void) {}
static inline void forge_finish_loading(void) {}
static inline void forge_shutdown(void) {}
static inline int forge_mod_count(void) { return 0; }
static inline const char *forge_mod_line(int i) { (void)i; return 0; }
static inline int forge_mod_config(const char *modid, int open) { (void)modid; (void)open; return 0; }
static inline const char *forge_status(void) {
    return "this build has no Forge layer, so .jar mods are ignored - rebuild with \"make forge\" (needs a JDK)";
}

#endif /* FORGE */

#endif
