/* forge_jvm.c - the optional embedded JVM that runs Forge 1.12.2 mods (Forge compatibility layer, FORGE=1 builds).
 *
 * The JVM is loaded at run time: jvm.dll (Windows) or libjvm.so (Unix) is opened with LoadLibrary / dlopen from a
 * Java home found in this order: the javaHome line of <gamedir>/slopcraft-forge.txt, $JAVA_HOME, the JDK bundled
 * under <root>/tools/jdk* (a Java 9+ one before a Java 8 one), then the usual system locations (OpenBSD ports
 * install /usr/local/jdk-17 and jdk-11). Java 8 and every later version run the layer: a Java 8 home keeps its
 * JVM in jre/bin/server (JDK) or bin/server (JRE), and fj_start leaves out the options Java 8 does not know.
 * Nothing links against jvm.lib / libjvm, so a FORGE=1 binary still starts on a machine without Java; forge_boot
 * then prints one line and the game runs unmodded.
 *
 * The game logic runs on one thread, which creates the JVM (and so is attached for the whole run). Every call into
 * Java goes through fj_call_* helpers that log a pending Java exception with its stack trace and clear it, so a
 * broken mod cannot take the game down; the Java side additionally catches per mod and disables the mod that threw. */
#include "forge_internal.h"
#include "../util.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#include <dirent.h>
#endif

JavaVM *fj_vm;
JNIEnv *fj_env;
static void *g_lib;

typedef jint (JNICALL *CreateJavaVM_t)(JavaVM **, void **, void *);
typedef jint (JNICALL *GetCreatedJavaVMs_t)(JavaVM **, jsize, jsize *);
typedef jint (JNICALL *GetDefaultJavaVMInitArgs_t)(void *);

static int fj_java9;     /* the JVM fj_start loaded is Java 9 or newer (has modules); 0 for Java 8 */

static int path_exists(const char *p) { return file_exists(p); }

/* candidate library paths inside one Java home */
static int find_libjvm(const char *home, char *out, size_t n) {
#ifdef _WIN32
    static const char *const rel[] = {"bin/server/jvm.dll", "bin/client/jvm.dll", "jre/bin/server/jvm.dll", "jre/bin/client/jvm.dll", NULL};
#else
    static const char *const rel[] = {"lib/server/libjvm.so", "lib/client/libjvm.so", "lib/amd64/server/libjvm.so",
                                      "jre/lib/amd64/server/libjvm.so", "jre/lib/server/libjvm.so", "lib/aarch64/server/libjvm.so",
                                      "jre/lib/i386/client/libjvm.so", "lib/libjvm.so", NULL};
#endif
    for (int i = 0; rel[i]; i++) {
        snprintf(out, n, "%s/%s", home, rel[i]);
        if (path_exists(out)) return 1;
    }
    return 0;
}

/* One candidate of a directory scan: a Java 9+ home (it has the lib/modules image, JDK and JRE alike) ends the scan;
 * the first Java 8 one is kept in case no newer one follows. Returns 1 when the scan can stop. */
static int consider_home(const char *cand, char *home, size_t n, char *lib, size_t ln, int *have8) {
    char l[1200], modules[1200];
    if (!find_libjvm(cand, l, sizeof l)) return 0;
    snprintf(modules, sizeof modules, "%s/lib/modules", cand);
    int newer = path_exists(modules);
    if (newer || !*have8) {
        snprintf(home, n, "%s", cand);
        snprintf(lib, ln, "%s", l);
        if (!newer) *have8 = 1;
    }
    return newer;
}

/* A directory matching <dir>/<prefix>* that holds a JVM: the first of Java 9 or newer, else the first Java 8 one, so
 * which one a directory with both picks does not depend on the order the system lists them in. */
static int scan_dir_for_home(const char *dir, const char *prefix, char *home, size_t n, char *lib, size_t ln) {
    char cand[1200];
    int have8 = 0, done = 0;
#ifdef _WIN32
    char pat[1200];
    snprintf(pat, sizeof pat, "%s/%s*", dir, prefix);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        snprintf(cand, sizeof cand, "%s/%s", dir, fd.cFileName);
        done = consider_home(cand, home, n, lib, ln, &have8);
    } while (!done && FindNextFileA(h, &fd));
    FindClose(h);
#else
    DIR *d = opendir(dir);
    if (!d) return 0;
    struct dirent *e;
    size_t pl = strlen(prefix);
    while (!done && (e = readdir(d))) {
        if (strncmp(e->d_name, prefix, pl) || e->d_name[0] == '.') continue;
        snprintf(cand, sizeof cand, "%s/%s", dir, e->d_name);
        done = consider_home(cand, home, n, lib, ln, &have8);
    }
    closedir(d);
#endif
    return done || have8;
}

int fj_find_java(const char *setting, const char *root, char *home, size_t n, char *lib, size_t ln) {
    if (setting && *setting) {
        snprintf(home, n, "%s", setting);
        if (find_libjvm(home, lib, ln)) return 1;
        log_warn("forge: javaHome %s has no JVM library", setting);
    }
    const char *env = getenv("JAVA_HOME");
    if (env && *env) {
        snprintf(home, n, "%s", env);
        if (find_libjvm(home, lib, ln)) return 1;
    }
    if (root) {
        char tools[1100];
        snprintf(tools, sizeof tools, "%s/tools", root);
        if (scan_dir_for_home(tools, "jdk", home, n, lib, ln)) return 1;
        if (scan_dir_for_home(tools, "jre", home, n, lib, ln)) return 1;
    }
#ifdef _WIN32
    if (scan_dir_for_home("C:/Program Files/Java", "j", home, n, lib, ln)) return 1;
    if (scan_dir_for_home("C:/Program Files/Eclipse Adoptium", "j", home, n, lib, ln)) return 1;
#else
    static const char *const homes[] = {"/usr/local/jdk-17", "/usr/local/jdk-21", "/usr/local/jdk-11", "/usr/local/jdk-1.8.0",
                                        "/usr/lib/jvm/default-java", "/usr/lib/jvm/java-17-openjdk", "/usr/lib/jvm/java-11-openjdk",
                                        "/usr/local/openjdk17", "/usr/local/openjdk11", NULL};
    for (int i = 0; homes[i]; i++) {
        snprintf(home, n, "%s", homes[i]);
        if (find_libjvm(home, lib, ln)) return 1;
    }
    if (scan_dir_for_home("/usr/lib/jvm", "java-", home, n, lib, ln)) return 1;
    if (scan_dir_for_home("/usr/local", "jdk", home, n, lib, ln)) return 1;
#endif
    return 0;
}

int fj_start(const char *libpath, const char *home, const char *classpath, const char *extra_opts, const char *game_dir,
             char *err, size_t errlen) {
    if (fj_vm) return 1;
    (void)home;
#ifdef _WIN32
    /* LOAD_WITH_ALTERED_SEARCH_PATH is only honoured for a fully qualified path, and a Java home found through a
     * relative JAVA_HOME or through <root>/tools is not one, so both paths are made absolute first. jvm.dll's own
     * dependencies (vcruntime, jimage) live in the bin directory above its server/ or client/ one: <home>/bin on
     * Java 9 and newer, <home>/jre/bin in a Java 8 JDK. */
    char bin[1200], abslib[1200], absbin[1200];
    snprintf(bin, sizeof bin, "%s", libpath);
    for (int up = 0; up < 2; up++) {
        char *s = strrchr(bin, '/'), *b = strrchr(bin, '\\');
        if (b > s) s = b;
        if (s) *s = 0;
    }
    if (!GetFullPathNameA(libpath, sizeof abslib, abslib, NULL)) snprintf(abslib, sizeof abslib, "%s", libpath);
    if (!GetFullPathNameA(bin, sizeof absbin, absbin, NULL)) snprintf(absbin, sizeof absbin, "%s", bin);
    SetDllDirectoryA(absbin);
    g_lib = (void *)LoadLibraryExA(abslib, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    SetDllDirectoryA(NULL);
    if (!g_lib) { snprintf(err, errlen, "could not load %s (error %lu)", libpath, (unsigned long)GetLastError()); return 0; }
    CreateJavaVM_t create = (CreateJavaVM_t)(void (*)(void))GetProcAddress((HMODULE)g_lib, "JNI_CreateJavaVM");
    GetDefaultJavaVMInitArgs_t defaults =
        (GetDefaultJavaVMInitArgs_t)(void (*)(void))GetProcAddress((HMODULE)g_lib, "JNI_GetDefaultJavaVMInitArgs");
#else
    g_lib = dlopen(libpath, RTLD_NOW | RTLD_GLOBAL);
    if (!g_lib) { snprintf(err, errlen, "could not load %s (%s)", libpath, dlerror()); return 0; }
    CreateJavaVM_t create;
    *(void **)&create = dlsym(g_lib, "JNI_CreateJavaVM");
    GetDefaultJavaVMInitArgs_t defaults;
    *(void **)&defaults = dlsym(g_lib, "JNI_GetDefaultJavaVMInitArgs");
#endif
    if (!create) { snprintf(err, errlen, "%s has no JNI_CreateJavaVM", libpath); return 0; }
    /* Java 8 or 9+? Some options differ (Java 8 has no modules, so no --add-opens), and the JVM says which it is
     * before it is created: JNI_GetDefaultJavaVMInitArgs accepts JNI_VERSION_9 (0x00090000) only on a JVM of 9 or
     * newer. Written as a number because jni.h may be Java 8's, which does not name the constant. */
    fj_java9 = 0;
    if (defaults) {
        JavaVMInitArgs probe;
        memset(&probe, 0, sizeof probe);
        probe.version = 0x00090000;
        fj_java9 = defaults(&probe) == JNI_OK;
    }
    JavaVMOption opts[48];
    int no = 0;
    /* the shim built against the real libraries names two dozen jars after it (forge_main.c), so this is big */
    static char cp[32768];
    snprintf(cp, sizeof cp, "-Djava.class.path=%s", classpath);
    opts[no++].optionString = cp;
    /* DimensionType.register makes an enum constant at run time and names it, which needs java.lang's Enum open; and
     * Forge 1.12's mods were written for Java 8, where nothing of the JDK is closed: they reflect into a class loader
     * to add a jar to it (MixinBooter, FML's own CoreModManager), into fields and methods of the JDK's collections,
     * and Mixin into the class loaders' internals. The packages they reach are opened to them as Java 8 had them.
     * Java 8 has no modules - everything is open already - and does not know the option. */
    if (fj_java9) {
        static const char *const opens[] = {
            "--add-opens=java.base/java.lang=ALL-UNNAMED", "--add-opens=java.base/java.lang.reflect=ALL-UNNAMED",
            "--add-opens=java.base/java.lang.invoke=ALL-UNNAMED", "--add-opens=java.base/java.net=ALL-UNNAMED",
            "--add-opens=java.base/java.util=ALL-UNNAMED", "--add-opens=java.base/java.util.jar=ALL-UNNAMED",
            "--add-opens=java.base/java.io=ALL-UNNAMED", "--add-opens=java.base/java.nio=ALL-UNNAMED",
            "--add-opens=java.base/sun.nio.ch=ALL-UNNAMED", "--add-opens=java.base/java.security=ALL-UNNAMED",
            "--add-opens=java.base/jdk.internal.loader=ALL-UNNAMED", "--add-opens=java.base/jdk.internal.misc=ALL-UNNAMED",
        };
        for (size_t i = 0; i < sizeof opens / sizeof opens[0]; i++) opts[no++].optionString = (char *)opens[i];
    }
    opts[no++].optionString = "-Xrs";                 /* leave SIGINT / SIGTERM / console events to the game */
    opts[no++].optionString = "-Dfile.encoding=UTF-8";
    opts[no++].optionString = "-Djava.awt.headless=true";
    /* log4j's configuration: vanilla's log4j2.xml (on the class path in vanilla-resources.jar) writes logs/latest.log
     * relative to the working directory, which the launcher makes the game directory; here the game directory is an
     * argument, so the layer's own configuration factory writes <game_dir>/logs instead. A separate option each, as
     * the directory may hold spaces. */
    static char gd[1200];
    if (game_dir && *game_dir) {
        char abs[1024];
#ifdef _WIN32
        if (!GetFullPathNameA(game_dir, sizeof abs, abs, NULL)) snprintf(abs, sizeof abs, "%s", game_dir);
        for (char *q = abs; *q; q++) if (*q == '\\') *q = '/';
#else
        if (!realpath(game_dir, abs)) snprintf(abs, sizeof abs, "%s", game_dir);
#endif
        snprintf(gd, sizeof gd, "-Dslopcraft.gameDir=%s", abs);
        opts[no++].optionString = gd;
        opts[no++].optionString = "-Dlog4j.configurationFactory=slopcraft.forge.LogConfig";
    }
    /* user options from slopcraft-forge.txt (jvmArgs=-Xmx1G -Dfoo=bar), space separated */
    static char extra[1024];
    if (extra_opts && *extra_opts) {
        snprintf(extra, sizeof extra, "%s", extra_opts);
        for (char *t = strtok(extra, " "); t && no < (int)(sizeof opts / sizeof opts[0]); t = strtok(NULL, " ")) opts[no++].optionString = t;
    }
    for (int i = 0; i < no; i++) opts[i].extraInfo = NULL;
    JavaVMInitArgs args;
    memset(&args, 0, sizeof args);
    args.version = JNI_VERSION_1_8;
    args.nOptions = no;
    args.options = opts;
    args.ignoreUnrecognized = JNI_TRUE;
    jint r = create(&fj_vm, (void **)&fj_env, &args);
    if (r != JNI_OK) {
        snprintf(err, errlen, "JNI_CreateJavaVM failed (%d)", (int)r);
        fj_vm = NULL;
        fj_env = NULL;
        return 0;
    }
    return 1;
}

/* the calling thread's JNIEnv (attaches threads other than the game thread; the game never calls from them) */
JNIEnv *fj_get_env(void) {
    if (!fj_vm) return NULL;
    JNIEnv *env = NULL;
    if ((*fj_vm)->GetEnv(fj_vm, (void **)&env, JNI_VERSION_1_8) == JNI_OK) return env;
    if ((*fj_vm)->AttachCurrentThread(fj_vm, (void **)&env, NULL) != JNI_OK) return NULL;
    return env;
}

void fj_detach_thread(void) {
    if (fj_vm) (*fj_vm)->DetachCurrentThread(fj_vm);
}

void fj_shutdown(void) {
    /* DestroyJavaVM waits for every non-daemon Java thread; mods' threads would hang the exit, so the VM is left to
     * die with the process after the Java side has saved (Host.shutdown). */
    fj_vm = NULL;
    fj_env = NULL;
}

/* Logs and clears a pending exception with its Java stack trace (Throwable.printStackTrace goes to stderr).
 * Returns 1 if there was one. */
int fj_check(JNIEnv *env, const char *what) {
    if (!env || !(*env)->ExceptionCheck(env)) return 0;
    jthrowable ex = (*env)->ExceptionOccurred(env);
    (*env)->ExceptionClear(env);
    log_warn("forge: Java exception in %s", what);
    if (ex) {
        jclass tc = (*env)->FindClass(env, "java/lang/Throwable");
        jmethodID pst = tc ? (*env)->GetMethodID(env, tc, "printStackTrace", "()V") : NULL;
        if (pst) (*env)->CallVoidMethod(env, ex, pst);
        if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
        if (tc) (*env)->DeleteLocalRef(env, tc);
        (*env)->DeleteLocalRef(env, ex);
    }
    return 1;
}

/* ------------------------------------------------------------------ string helpers */
jstring fj_str(JNIEnv *env, const char *s) {
    if (!s) return NULL;
    /* NewStringUTF wants modified UTF-8; our strings are plain UTF-8 which only differs for NUL and
     * supplementary characters, so go through a byte array + String(byte[], "UTF-8") when needed */
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p >= 0xF0) {
            size_t n = strlen(s);
            jbyteArray b = (*env)->NewByteArray(env, (jsize)n);
            (*env)->SetByteArrayRegion(env, b, 0, (jsize)n, (const jbyte *)s);
            jclass sc = (*env)->FindClass(env, "java/lang/String");
            jmethodID ctor = (*env)->GetMethodID(env, sc, "<init>", "([BLjava/lang/String;)V");
            jstring cs = (*env)->NewStringUTF(env, "UTF-8");
            jstring r = (jstring)(*env)->NewObject(env, sc, ctor, b, cs);
            (*env)->DeleteLocalRef(env, b);
            (*env)->DeleteLocalRef(env, cs);
            (*env)->DeleteLocalRef(env, sc);
            return r;
        }
    }
    return (*env)->NewStringUTF(env, s);
}

/* copies a Java string as UTF-8 (modified UTF-8 for supplementary characters, which the game's font code accepts) */
char *fj_cstr(JNIEnv *env, jstring s, char *out, size_t n) {
    if (!n) return out;
    out[0] = 0;
    if (!s) return out;
    const char *u = (*env)->GetStringUTFChars(env, s, NULL);
    if (!u) return out;
    snprintf(out, n, "%s", u);
    (*env)->ReleaseStringUTFChars(env, s, u);
    return out;
}

char *fj_cstr_dup(JNIEnv *env, jstring s) {
    if (!s) return NULL;
    const char *u = (*env)->GetStringUTFChars(env, s, NULL);
    char *r = xstrdup(u ? u : "");
    if (u) (*env)->ReleaseStringUTFChars(env, s, u);
    return r;
}

/* ------------------------------------------------------------------ NBT across the boundary
 * Java's NBTTagCompound is written in the same binary form as nbt_serialize (a named root compound), so compounds
 * cross the boundary as byte[]: exact and free of lifetime questions. */
jbyteArray fj_nbt_to_java(JNIEnv *env, const Nbt *t) {
    if (!t) return NULL;
    size_t n = 0;
    uint8_t *d = nbt_serialize(t, &n);
    if (!d) return NULL;
    jbyteArray a = (*env)->NewByteArray(env, (jsize)n);
    if (a) (*env)->SetByteArrayRegion(env, a, 0, (jsize)n, (const jbyte *)d);
    free(d);
    return a;
}

Nbt *fj_nbt_from_java(JNIEnv *env, jbyteArray a) {
    if (!a) return NULL;
    jsize n = (*env)->GetArrayLength(env, a);
    if (n <= 0) return NULL;
    uint8_t *d = xmalloc((size_t)n);
    (*env)->GetByteArrayRegion(env, a, 0, n, (jbyte *)d);
    Nbt *t = nbt_parse(d, (size_t)n);
    free(d);
    return t;
}
