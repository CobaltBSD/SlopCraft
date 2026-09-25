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

/* Looks for a Java home holding a JVM library: setting (from slopcraft-forge.txt) first, then $JAVA_HOME, then
 * <root>/tools/jdk-*, then the usual system locations. Fills home and lib; returns 0 when there is no Java. */
int fj_find_java(const char *setting, const char *root, char *home, size_t n, char *lib, size_t ln);

/* dlopen/LoadLibrary the JVM library and JNI_CreateJavaVM. Returns 0 with a message in err on failure. */
int fj_start(const char *libpath, const char *home, const char *classpath, const char *extra_opts,
             char *err, size_t errlen);

JNIEnv *fj_get_env(void);
void fj_detach_thread(void);
void fj_shutdown(void);

/* Logs and clears a pending Java exception with its stack trace. Returns 1 if there was one, so a caller can say
 * "the Java side failed" without ever propagating a Java failure into the game. */
int fj_check(JNIEnv *env, const char *what);

/* --- strings and NBT across the boundary ---------------------------------------------------------------------- */
jstring fj_str(JNIEnv *env, const char *s);
char *fj_cstr(JNIEnv *env, jstring s, char *out, size_t n);
char *fj_cstr_dup(JNIEnv *env, jstring s);
jbyteArray fj_nbt_to_java(JNIEnv *env, const Nbt *t);
Nbt *fj_nbt_from_java(JNIEnv *env, jbyteArray a);

#endif
