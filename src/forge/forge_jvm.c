/* forge_jvm.c - the optional embedded JVM that runs Forge 1.12.2 mods (Forge compatibility layer, FORGE=1 builds).
 *
 * The JVM is loaded at run time: jvm.dll (Windows) or libjvm.so (Unix) is opened with LoadLibrary / dlopen from a
 * Java 8 home found in this order: the javaHome line of <gamedir>/slopcraft-forge.txt, $JAVA_HOME, the JDK bundled
 * under <root>/tools/jdk*, then the usual system locations (/usr/local/jdk-1.8.0 from OpenBSD's ports,
 * /usr/local/openjdk8 on FreeBSD, /usr/lib/jvm/java-8-* and java-1.8.0-* on Linux). Java 8 is the only Java the
 * layer runs on - Forge 1.12.2's own - so the search passes over any other home, and fj_start refuses a JVM that is
 * not Java 8 before creating it, with a line in the log that says so. A Java 8 home keeps its JVM in
 * jre/bin/server (JDK) or bin/server (JRE). Nothing links against jvm.lib / libjvm, so a FORGE=1 binary still
 * starts on a machine without Java; forge_boot then prints one line and the game runs unmodded.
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

static int path_exists(const char *p) { return file_exists(p); }

/* candidate library paths inside one Java 8 home: a JDK's jre/ or a JRE. Java 8 keeps libjvm under lib/<arch>/ -
 * amd64, aarch64, riscv64 (the riscv64 ports of 8 are downstream ones) - and only this build's own architecture's
 * can be loaded into it, so that is the one looked for. */
#if defined(__x86_64__) || defined(_M_X64)
#define JVM_ARCH "amd64"
#elif defined(__aarch64__) || defined(_M_ARM64)
#define JVM_ARCH "aarch64"
#elif defined(__riscv)
#define JVM_ARCH "riscv64"
#else
#define JVM_ARCH "i386"
#endif
static int find_libjvm(const char *home, char *out, size_t n) {
#ifdef _WIN32
    static const char *const rel[] = {"bin/server/jvm.dll", "bin/client/jvm.dll", "jre/bin/server/jvm.dll", "jre/bin/client/jvm.dll", NULL};
#else
    static const char *const rel[] = {"lib/" JVM_ARCH "/server/libjvm.so", "jre/lib/" JVM_ARCH "/server/libjvm.so",
                                      "jre/lib/server/libjvm.so", "jre/lib/" JVM_ARCH "/client/libjvm.so",
                                      "lib/libjvm.so", NULL};
#endif
    for (int i = 0; rel[i]; i++) {
        snprintf(out, n, "%s/%s", home, rel[i]);
        if (path_exists(out)) return 1;
    }
    return 0;
}

/* A home that is not Java 8: it has the lib/modules image that every Java 9 and newer has (JDK and JRE alike) and
 * Java 8 does not. fj_start's probe is the check that decides; this one lets the search pass such a home over. */
static int newer_than_8(const char *home) {
    char modules[1200];
    snprintf(modules, sizeof modules, "%s/lib/modules", home);
    return path_exists(modules);
}

/* One candidate of a directory scan: a Java 8 home with a JVM in it ends the scan. Returns 1 when it does. */
static int consider_home(const char *cand, char *home, size_t n, char *lib, size_t ln) {
    char l[1200];
    if (!find_libjvm(cand, l, sizeof l) || newer_than_8(cand)) return 0;
    snprintf(home, n, "%s", cand);
    snprintf(lib, ln, "%s", l);
    return 1;
}

/* The first directory matching <dir>/<prefix>* that is a Java 8 home with a JVM in it. */
static int scan_dir_for_home(const char *dir, const char *prefix, char *home, size_t n, char *lib, size_t ln) {
    char cand[1200];
    int done = 0;
#ifdef _WIN32
    char pat[1200];
    snprintf(pat, sizeof pat, "%s/%s*", dir, prefix);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        snprintf(cand, sizeof cand, "%s/%s", dir, fd.cFileName);
        done = consider_home(cand, home, n, lib, ln);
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
        done = consider_home(cand, home, n, lib, ln);
    }
    closedir(d);
#endif
    return done;
}

/* A home named by the player (javaHome, JAVA_HOME): taken when it is Java 8, said why not otherwise. */
static int named_home(const char *what, const char *path, char *home, size_t n, char *lib, size_t ln) {
    snprintf(home, n, "%s", path);
    if (!find_libjvm(home, lib, ln)) {
        log_warn("forge: %s %s has no Java 8 JVM library", what, path);
        return 0;
    }
    if (newer_than_8(home)) {
        log_warn("forge: %s %s is not Java 8 (it has lib/modules, which Java 9 and newer have): the Forge layer runs "
                 "on Java 8 only, so it is passed over", what, path);
        return 0;
    }
    return 1;
}

int fj_find_java(const char *setting, const char *root, char *home, size_t n, char *lib, size_t ln) {
    if (setting && *setting && named_home("javaHome", setting, home, n, lib, ln)) return 1;
    const char *env = getenv("JAVA_HOME");
    if (env && *env && named_home("JAVA_HOME", env, home, n, lib, ln)) return 1;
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
    /* OpenBSD's devel/jdk/1.8, FreeBSD's java/openjdk8, NetBSD's lang/openjdk8, then Linux's (Arch, Debian) */
    static const char *const homes[] = {"/usr/local/jdk-1.8.0", "/usr/local/openjdk8", "/usr/pkg/java/openjdk8",
                                        "/usr/lib/jvm/java-8-openjdk", "/usr/lib/jvm/java-8-openjdk-amd64",
                                        "/usr/lib/jvm/java-8-openjdk-arm64", "/usr/lib/jvm/java-8-openjdk-riscv64", NULL};
    for (int i = 0; homes[i]; i++) {
        snprintf(home, n, "%s", homes[i]);
        if (find_libjvm(home, lib, ln) && !newer_than_8(home)) return 1;
    }
    if (scan_dir_for_home("/usr/lib/jvm", "java-8-", home, n, lib, ln)) return 1;
    if (scan_dir_for_home("/usr/lib/jvm", "java-1.8.0-", home, n, lib, ln)) return 1;   /* Fedora, openSUSE */
    if (scan_dir_for_home("/usr/local", "jdk-1.8", home, n, lib, ln)) return 1;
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
     * dependencies (vcruntime and the rest) live in the bin directory above its server/ or client/ one: <home>/bin
     * in a JRE, <home>/jre/bin in a JDK. */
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
    /* an object pointer copied into a function pointer, the way POSIX says dlsym is used */
    CreateJavaVM_t create;
    void *sym = dlsym(g_lib, "JNI_CreateJavaVM");
    memcpy(&create, &sym, sizeof create);
    GetDefaultJavaVMInitArgs_t defaults;
    sym = dlsym(g_lib, "JNI_GetDefaultJavaVMInitArgs");
    memcpy(&defaults, &sym, sizeof defaults);
#endif
    /* Java 8 or not? Forge 1.12.2 and its mods were written for Java 8 (they reflect into the JDK's class loaders and
     * collections, which only Java 8 leaves open), and Java 8 is the only Java the layer runs on. The JVM says which
     * it is before it is created: JNI_GetDefaultJavaVMInitArgs accepts JNI_VERSION_1_8 on Java 8 and later, and
     * JNI_VERSION_9 (0x00090000, written as a number because Java 8's jni.h does not name it) only on Java 9 and
     * later. Anything else is unloaded again and refused, with the reason in err for the log. */
    int has8 = 0, has9 = 0;
    if (defaults) {
        JavaVMInitArgs probe;
        memset(&probe, 0, sizeof probe);
        probe.version = JNI_VERSION_1_8;
        has8 = defaults(&probe) == JNI_OK;
        memset(&probe, 0, sizeof probe);
        probe.version = 0x00090000;
        has9 = defaults(&probe) == JNI_OK;
    }
    if (!create || !has8 || has9) {
        if (!create) snprintf(err, errlen, "%s has no JNI_CreateJavaVM", libpath);
        else if (!defaults) snprintf(err, errlen, "%s has no JNI_GetDefaultJavaVMInitArgs, so its Java version is unknown; "
                                     "the Forge layer runs on Java 8 only", libpath);
        else snprintf(err, errlen, "%s is Java %s, and the Forge layer runs on Java 8 only: set javaHome in "
                      "slopcraft-forge.txt (or JAVA_HOME) to a Java 8", libpath, has9 ? "9 or newer" : "7 or older");
#ifdef _WIN32
        FreeLibrary((HMODULE)g_lib);
#else
        dlclose(g_lib);
#endif
        g_lib = NULL;
        return 0;
    }
    JavaVMOption opts[48];
    int no = 0;
    /* the shim built against the real libraries names two dozen jars after it (forge_main.c), so this is big */
    static char cp[32768];
    snprintf(cp, sizeof cp, "-Djava.class.path=%s", classpath);
    opts[no++].optionString = cp;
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
