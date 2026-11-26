/* forge_internal.h - what the files under src/forge share. Not included from anywhere else in the client: the rest
 * of the game sees the layer through src/forge.h alone, which is why nothing outside this directory needs jni.h. */
#ifndef SLOPCRAFT_FORGE_INTERNAL_H
#define SLOPCRAFT_FORGE_INTERNAL_H

#include <jni.h>
#include <stddef.h>
#include "../forge.h"
#include "../util.h"      /* log_*, xmalloc, file_exists, Nbt and the NBT codec */

/* The virtual machine, and the game thread's environment. Both are NULL until fj_start succeeds and after
 * fj_shutdown; every entry point checks. */
extern JavaVM *fj_vm;
extern JNIEnv *fj_env;

/* --- forge_jvm.c: finding, loading and starting a JVM without linking against one ----------------------------- */

/* Looks for a Java 8 home holding a JVM library: setting (from slopcraft-forge.txt) first, then $JAVA_HOME, then
 * <root>/tools/jdk*, then the usual system locations; a home of any other Java is passed over. Fills home and lib;
 * returns 0 when there is no Java 8. */
int fj_find_java(const char *setting, const char *root, char *home, size_t n, char *lib, size_t ln);

/* dlopen/LoadLibrary the JVM library and JNI_CreateJavaVM. Returns 0 with a message in err on failure, and on a
 * JVM that is not Java 8, which is refused before it is created. game_dir
 * (may be NULL) is the game directory: log4j's files go under <game_dir>/logs, as the launcher's working directory
 * puts vanilla's and Forge's (slopcraft.forge.LogConfig), not into whatever directory the game was started from. */
int fj_start(const char *libpath, const char *home, const char *classpath, const char *extra_opts,
             const char *game_dir, char *err, size_t errlen);

JNIEnv *fj_get_env(void);
void fj_detach_thread(void);
void fj_shutdown(void);

/* Logs and clears a pending Java exception with its stack trace. Returns 1 if there was one, so a caller can say
 * "the Java side failed" without ever propagating a Java failure into the game. */
int fj_check(JNIEnv *env, const char *what);

/* --- forge_bridge.c: the engine bridge (NativeBridge's natives, Bridge's callbacks); 0 when the shim has none */
int forge_bridge_install(JNIEnv *env);
/* forge_main.c installs the engine bridge through this, which forge_bridge_register sets: a program that links the
 * loader without the engine (tests/test_forge.c) has no bridge, and the loader runs without one */
extern int (*g_forge_bridge_install)(JNIEnv *env);
/* --- forge_ext.c: the features shared with the Lua API (channels, the session, ...); called by the bridge install */
void forge_ext_install(JNIEnv *env);
/* --- forge_sim.inc (included by forge_bridge.c): the entities a Forge mod's classes simulate (slopcraft.forge.Sim); called by the bridge install */
void forge_sim_install(JNIEnv *env);
/* and the state it keeps names by: forge_ext.c's Engine.entityInt / entityFloat ask it first (1 when it knew key) */
struct Entity;
int forge_sim_prop(struct Entity *e, const char *key, int set, double value, double *out);
/* forge_bridge.c: a slopcraft.forge.GuiOps recording replayed with the engine's GUI drawing (res[0] the ops,
 * res[strings_at] the strings) */
void forge_gui_replay(JNIEnv *env, jobjectArray res, int strings_at);
/* the same in pieces: a piece now (GLBridge.flush), and the end of the drawing */
void forge_gui_replay_chunk(JNIEnv *env, jobjectArray res, int strings_at);
void forge_gui_replay_end(void);
/* forge_ext.c: what a mod's own GL calls changed of the engine's state, put back (a no-op when it made none) */
void forge_gl_settle(void);
/* forge_main.c: called once the mods have finished loading (post-initialisation), with the JVM's env */
extern void (*g_forge_loaded_hook)(JNIEnv *env);

/* --- strings and NBT across the boundary ---------------------------------------------------------------------- */
jstring fj_str(JNIEnv *env, const char *s);
char *fj_cstr(JNIEnv *env, jstring s, char *out, size_t n);
char *fj_cstr_dup(JNIEnv *env, jstring s);
jbyteArray fj_nbt_to_java(JNIEnv *env, const Nbt *t);
Nbt *fj_nbt_from_java(JNIEnv *env, jbyteArray a);

#endif
