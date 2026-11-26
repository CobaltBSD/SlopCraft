/* forge_main.c - the Forge compatibility layer's entry points (src/forge.h) and the C half of the Java boundary.
 *
 * Sequence, all of it best-effort and none of it fatal:
 *
 *   forge_boot            there are jars in <gamedir>/mods and the layer is not turned off
 *                         -> find a JVM, start it on slopcraft-forge.jar, register the natives of
 *                            slopcraft.forge.Native, call Host.boot: discovery, construction, preInit, registries
 *   forge_finish_loading  Host.finishLoading: init, IMC, postInit
 *   forge_loading_complete  Host.loadingComplete: loadComplete, after the engine has baked the models
 *   forge_shutdown        the VM is left to die with the process (see fj_shutdown)
 *
 * Anything that goes wrong - no Java, no shim jar, a broken mod, a Java exception - is one warning in the log and
 * an unmodded game. A FORGE=1 build on a machine with no Java behaves exactly like a build without FORGE.
 *
 * Settings live in <gamedir>/slopcraft-forge.txt, one "key=value" per line (# comments, blank lines ignored):
 *
 *   enabled=0                    do not start Java at all
 *   javaHome=/usr/local/jdk-1.8.0   use this Java 8 rather than searching (the layer runs on Java 8 only)
 *   jar=/path/slopcraft-forge.jar   the API shim, if it is not next to the executable
 *   jvmArgs=-Xmx1G -Dfoo=bar     extra JVM options, space separated
 */
#include "forge_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
extern char g_jvm_java_version[64];   /* mods.c (mods.h): the F3 screen's "Java:" line */
#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#endif
#ifdef __OpenBSD__
#include <link.h>
#ifndef PT_OPENBSD_WXNEEDED
#define PT_OPENBSD_WXNEEDED 0x65a3dbe7
#endif

/* HotSpot's code cache is memory that is writable and executable at once, which OpenBSD's W^X allows only to a
 * process whose executable carries PT_OPENBSD_WXNEEDED (and which the kernel then runs only from a file system
 * mounted wxallowed). Without it the JVM fails with "Could not reserve enough space for code cache" - and HotSpot
 * ends the whole process when it fails to initialise, so the game would go with it. A build with the layer in links
 * the client with -z wxneeded on OpenBSD (tools/gen/jvmlink.sh); a client linked some other way is asked here, first.
 * dl_iterate_phdr reports the executable first, and the callback stops there. */
static int exe_phdr_cb(struct dl_phdr_info *info, size_t size, void *data) {
    (void)size;
    for (int i = 0; i < info->dlpi_phnum; i++)
        if (info->dlpi_phdr[i].p_type == PT_OPENBSD_WXNEEDED) *(int *)data = 1;
    return 1;
}

static int exe_wxneeded(void) {
    int found = 0;
    dl_iterate_phdr(exe_phdr_cb, &found);
    return found;
}
#endif

static int g_booted;                 /* Host.boot ran and returned >= 0 */
static char g_jar[1200];             /* the shim jar forge_will_boot / forge_boot found */
static char g_status[320];           /* why the jars in mods/ were not loaded; empty when they were */
static jclass g_host;                /* global ref to slopcraft.forge.Host */
static char **g_mod_lines;
static int g_mod_count;

/* ------------------------------------------------------------------ settings */

struct settings {
    int enabled;
    char java_home[512];
    char jar[1024];
    char jvm_args[512];
};

static void settings_load(struct settings *s, const char *gamedir) {
    memset(s, 0, sizeof *s);
    s->enabled = 1;
    char path[1200];
    snprintf(path, sizeof path, "%s/slopcraft-forge.txt", gamedir);
    size_t len = 0;
    char *text = (char *)file_read(path, &len);
    if (!text) return;
    for (char *line = text, *next; line && line < text + len; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        char *eq = strchr(line, '=');
        if (!eq || line[0] == '#') continue;
        *eq = 0;
        char *key = line, *val = eq + 1;
        for (char *p = val + strlen(val); p > val && (p[-1] == '\r' || p[-1] == ' ' || p[-1] == '\t'); p--) p[-1] = 0;
        while (*key == ' ' || *key == '\t') key++;
        if (!strcmp(key, "enabled")) s->enabled = atoi(val);
        else if (!strcmp(key, "javaHome")) snprintf(s->java_home, sizeof s->java_home, "%s", val);
        else if (!strcmp(key, "jar")) snprintf(s->jar, sizeof s->jar, "%s", val);
        else if (!strcmp(key, "jvmArgs")) snprintf(s->jvm_args, sizeof s->jvm_args, "%s", val);
    }
    free(text);
}

/* ------------------------------------------------------------------ is there anything to load? */

/* Whether a jar names an entry: its central directory holds every entry's name, uncompressed, at the end of the
 * file, so a byte search over the tail finds it without inflating anything. */
static int jar_has_entry(const char *jar, const char *entry) {
    FILE *f = fopen(jar, "rb");
    long size, from;
    size_t n, el = strlen(entry);
    char *buf;
    int found = 0;
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    size = ftell(f);
    from = size > (8L << 20) ? size - (8L << 20) : 0;
    fseek(f, from, SEEK_SET);
    buf = xmalloc((size_t)(size - from) + 1);
    n = fread(buf, 1, (size_t)(size - from), f);
    fclose(f);
    for (size_t i = 0; !found && i + el <= n; i++) found = buf[i] == entry[0] && !memcmp(buf + i, entry, el);
    free(buf);
    return found;
}

/* one file of mods/: a .jar or .zip, which the layer loads */
static int mod_file(const char *name) {
    const char *dot = strrchr(name, '.');
    return dot && (!strcmp(dot, ".jar") || !strcmp(dot, ".zip"));
}

/* True when <gamedir>/mods holds at least one .jar or .zip. Starting a JVM takes a good fraction of a second and
 * 30-odd megabytes, so a FORGE=1 build that finds no mods never pays for one. */
static int mods_present(const char *gamedir) {
    char dir[1200];
    snprintf(dir, sizeof dir, "%s/mods", gamedir);
    int found = 0;
#ifdef _WIN32
    char pat[1300];
    snprintf(pat, sizeof pat, "%s/*", dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if (mod_file(fd.cFileName)) found = 1;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    DIR *d = opendir(dir);
    if (!d) return 0;
    struct dirent *e;
    while ((e = readdir(d)))
        if (mod_file(e->d_name)) found = 1;
    closedir(d);
#endif
    return found;
}

/* The API shim jar: the setting, then beside the game directory, then the two places the build puts it. */
static int find_jar(const struct settings *s, const char *root, const char *gamedir, char *out, size_t n) {
    if (s->jar[0]) {
        snprintf(out, n, "%s", s->jar);
        if (file_exists(out)) return 1;
        log_warn("forge: jar %s does not exist", s->jar);
    }
    static const char *const rel[] = {"slopcraft-forge.jar", "build/slopcraft-forge.jar", NULL};
    for (int i = 0; rel[i]; i++) {
        snprintf(out, n, "%s/%s", gamedir, rel[i]);
        if (file_exists(out)) return 1;
        snprintf(out, n, "%s/%s", root, rel[i]);
        if (file_exists(out)) return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------ the natives slopcraft.forge.Native declares */

static int (*g_progress_hook)(int op, int bar, const char *text, int steps);
static void (*g_pump_hook)(void);

void forge_set_splash_hooks(int (*progress)(int op, int bar, const char *text, int steps), void (*pump)(void)) {
    g_progress_hook = progress;
    g_pump_hook = pump;
}

static void JNICALL n_log(JNIEnv *env, jclass cls, jint level, jstring msg) {
    (void)cls;
    char buf[2048];
    fj_cstr(env, msg, buf, sizeof buf);
    if (level > 0) log_warn("%s", buf);
    else log_info("%s", buf);
    /* a mod's log line is the loading screen's chance to redraw in a long stretch without a progress step (the
     * hook draws only on the client thread, and only while the loading screen is up) */
    if (g_pump_hook) g_pump_hook();
}

static jstring JNICALL n_game_version(JNIEnv *env, jclass cls) {
    (void)cls;
    return fj_str(env, "1.12.2");
}

/* FML's ProgressManager (Native.progress): op 0 push(title, steps) returns the bar's handle, 1 step(bar, message),
 * 2 pop(bar). The loading screen draws the bars (forge_set_splash_hooks); with nobody listening the handle is 0. */
static jint JNICALL n_progress(JNIEnv *env, jclass cls, jint op, jint bar, jstring text, jint steps) {
    (void)cls;
    char buf[512];
    fj_cstr(env, text, buf, sizeof buf);
    return g_progress_hook ? (jint)g_progress_hook((int)op, (int)bar, buf, (int)steps) : 0;
}

static const JNINativeMethod g_natives[] = {
    {(char *)"log", (char *)"(ILjava/lang/String;)V", (void *)(uintptr_t)(void (*)(void))n_log},
    {(char *)"gameVersion", (char *)"()Ljava/lang/String;", (void *)(uintptr_t)(void (*)(void))n_game_version},
};

/* A transformer of the game class loader's (LaunchClassLoader.registerTransformer), put in before the layer loads a
 * class of its own: Forge's EventSubscriptionTransformer, the part the layer needs (slopcraft.forge.EventTransformer),
 * has to see every event class as it is defined, and the layer's classes load event classes as they are linked. */
static void early_transformer(JNIEnv *env, const char *name) {
    jclass cl = (*env)->FindClass(env, "java/lang/ClassLoader");
    jmethodID sys = cl ? (*env)->GetStaticMethodID(env, cl, "getSystemClassLoader", "()Ljava/lang/ClassLoader;") : NULL;
    jobject loader = sys ? (*env)->CallStaticObjectMethod(env, cl, sys) : NULL;
    jclass lc = loader ? (*env)->GetObjectClass(env, loader) : NULL;
    jmethodID reg = lc ? (*env)->GetMethodID(env, lc, "registerTransformer", "(Ljava/lang/String;)V") : NULL;
    if (reg) {
        jstring s = fj_str(env, name);
        (*env)->CallVoidMethod(env, loader, reg, s);
        if (s) (*env)->DeleteLocalRef(env, s);
    }
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);   /* not the game class loader: nothing to do */
    if (lc) (*env)->DeleteLocalRef(env, lc);
    if (loader) (*env)->DeleteLocalRef(env, loader);
    if (cl) (*env)->DeleteLocalRef(env, cl);
}

static int register_natives(JNIEnv *env) {
    jclass c = (*env)->FindClass(env, "slopcraft/forge/Native");
    if (!c) { fj_check(env, "finding slopcraft.forge.Native"); return 0; }
    jint r = (*env)->RegisterNatives(env, c, g_natives, (jint)(sizeof g_natives / sizeof g_natives[0]));
    if (r == JNI_OK) {
        /* the progress bars on their own: a shim from before them has no Native.progress and still loads (its
         * ProgressManager then draws nothing) */
        static const JNINativeMethod progress[] = {
            {(char *)"progress", (char *)"(IILjava/lang/String;I)I", (void *)(uintptr_t)(void (*)(void))n_progress},
        };
        if ((*env)->RegisterNatives(env, c, progress, 1) != JNI_OK) (*env)->ExceptionClear(env);
    }
    (*env)->DeleteLocalRef(env, c);
    if (r != JNI_OK) { fj_check(env, "RegisterNatives"); return 0; }
    return 1;
}

/* ------------------------------------------------------------------ the mods screen's lines */

/* Host.modList packs a mod into one tab separated line; field n of it, or "" */
static void mod_field(const char *line, int n, char *out, size_t len) {
    out[0] = 0;
    for (const char *p = line; p; ) {
        const char *tab = strchr(p, '\t');
        size_t l = tab ? (size_t)(tab - p) : strlen(p);
        if (n-- == 0) {
            if (l >= len) l = len - 1;
            memcpy(out, p, l);
            out[l] = 0;
            return;
        }
        p = tab ? tab + 1 : NULL;
    }
}

static void read_mod_list(JNIEnv *env) {
    jmethodID m = (*env)->GetStaticMethodID(env, g_host, "modList", "()[Ljava/lang/String;");
    if (!m) { fj_check(env, "Host.modList"); return; }
    jobjectArray a = (jobjectArray)(*env)->CallStaticObjectMethod(env, g_host, m);
    if (fj_check(env, "Host.modList") || !a) return;
    jsize n = (*env)->GetArrayLength(env, a);
    if (n > 0) {
        g_mod_lines = (char **)xmalloc((size_t)n * sizeof *g_mod_lines);
        for (jsize i = 0; i < n; i++) {
            jstring s = (jstring)(*env)->GetObjectArrayElement(env, a, i);
            g_mod_lines[i] = fj_cstr_dup(env, s);
            (*env)->DeleteLocalRef(env, s);
        }
        g_mod_count = (int)n;
    }
    (*env)->DeleteLocalRef(env, a);
}

/* ------------------------------------------------------------------ src/forge.h */

int (*g_forge_bridge_install)(JNIEnv *env);

int forge_boot(const char *root, const char *gamedir) {
    struct settings s;
    settings_load(&s, gamedir);
    if (!s.enabled) {
        snprintf(g_status, sizeof g_status, "the Forge layer is turned off in %s/slopcraft-forge.txt", gamedir);
        return 0;
    }
    if (!mods_present(gamedir)) return 0;      /* no mods: no JVM, no message, nothing to explain */

    char jar[1200];
    if (!find_jar(&s, root, gamedir, jar, sizeof jar)) {
        snprintf(g_status, sizeof g_status, "no slopcraft-forge.jar beside the client; build it with \"make -C java\"");
        log_warn("forge: there are mods in %s/mods but no slopcraft-forge.jar; build it with \"make -C java\"", gamedir);
        return -2;
    }
    snprintf(g_jar, sizeof g_jar, "%s", jar);
    char home[1024], lib[1200];
    if (!fj_find_java(s.java_home, root, home, sizeof home, lib, sizeof lib)) {
        snprintf(g_status, sizeof g_status,
                 "no Java 8 on this machine; install a Java 8 JRE, or set javaHome in %s/slopcraft-forge.txt", gamedir);
        log_warn("forge: there are mods in %s/mods but no Java 8 (the only Java the layer runs on); set javaHome in "
                 "slopcraft-forge.txt or JAVA_HOME", gamedir);
        return -1;
    }
#ifdef __OpenBSD__
    if (!exe_wxneeded()) {
        snprintf(g_status, sizeof g_status,
                 "this client was not linked for a JVM (OpenBSD W^X); build it again with the layer in (make FORGE=yes)");
        log_warn("forge: this executable has no PT_OPENBSD_WXNEEDED, so OpenBSD would refuse the JVM its code cache "
                 "and the JVM would end the game; build the client again with \"make FORGE=yes\" (it links -z wxneeded) and run it "
                 "from a file system mounted wxallowed. The game runs unmodded");
        return -1;
    }
#endif
    /* The shim built against the real libraries has a class path file beside it: the vanilla resources jar and
     * the library jars, one per line, relative to the project root. The shim built without them has none. */
    static char classpath[32000];
    snprintf(classpath, sizeof classpath, "%s", jar);
    {
        char cpf[1300];
        size_t len = 0;
        char *text;
        snprintf(cpf, sizeof cpf, "%.*s.classpath", (int)(strlen(jar) > 4 ? strlen(jar) - 4 : strlen(jar)), jar);
        text = (char *)file_read(cpf, &len);
        if (text) {
#ifdef _WIN32
            const char sep = ';';
#else
            const char sep = ':';
#endif
            int entries = 0;
            for (char *line = text, *next; line && line < text + len; line = next) {
                next = strchr(line, '\n');
                if (next) *next++ = 0;
                size_t l = strlen(line);
                while (l && (line[l - 1] == '\r' || line[l - 1] == ' ')) line[--l] = 0;
                if (!l) continue;
                size_t at = strlen(classpath);
                if (line[0] == '/' || (l > 1 && line[1] == ':'))
                    snprintf(classpath + at, sizeof classpath - at, "%c%s", sep, line);
                else
                    snprintf(classpath + at, sizeof classpath - at, "%c%s/%s", sep, root, line);
                entries++;
            }
            free(text);
            log_info("forge: %d library jar(s) on the class path (%s)", entries, cpf);
        }
    }
    /* The game class loader (net.minecraft.launchwrapper.LaunchClassLoader, the one FML runs under) becomes the
     * JVM's system class loader when the shim has it: then Forge's own code sees the mods' classes by name, and a
     * coremod's transformers see every class the game defines. An older shim without it runs as before. */
    static char jvm_args[1400];
    snprintf(jvm_args, sizeof jvm_args, "%s%s",
             jar_has_entry(jar, "net/minecraft/launchwrapper/LaunchClassLoader.class")
                 ? "-Djava.system.class.loader=net.minecraft.launchwrapper.LaunchClassLoader -Xshare:off " : "",
             s.jvm_args);
    char err[512] = "";
    if (!fj_start(lib, home, classpath, jvm_args, gamedir, err, sizeof err)) {
        snprintf(g_status, sizeof g_status, "the JVM in %s would not start: %s", home, err);
        log_warn("forge: could not start the JVM in %s: %s; the game runs unmodded", home, err);
        return -1;
    }
    JNIEnv *env = fj_env;
    {
        /* which Java this is: a Java 8 (fj_start refuses any other), and its build, VM and vendor are worth a line.
         * Only JDK classes are touched, so nothing of the layer's is loaded before early_transformer below. */
        static const char *const keys[] = {"java.version", "java.vm.name", "java.vm.version", "java.vendor"};
        char val[4][128];
        jclass sys = (*env)->FindClass(env, "java/lang/System");
        jmethodID gp = sys ? (*env)->GetStaticMethodID(env, sys, "getProperty", "(Ljava/lang/String;)Ljava/lang/String;") : NULL;
        for (int i = 0; i < 4; i++) {
            val[i][0] = 0;
            if (!gp) continue;
            jstring k = fj_str(env, keys[i]);
            jstring v = (jstring)(*env)->CallStaticObjectMethod(env, sys, gp, k);
            if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
            fj_cstr(env, v, val[i], sizeof val[i]);
            if (v) (*env)->DeleteLocalRef(env, v);
            if (k) (*env)->DeleteLocalRef(env, k);
        }
        if (sys) (*env)->DeleteLocalRef(env, sys);
        if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
        log_info("forge: Java %s (%s %s, %s) from %s", val[0][0] ? val[0] : "?", val[1], val[2], val[3], home);
        snprintf(g_jvm_java_version, sizeof g_jvm_java_version, "%s", val[0]);   /* the F3 screen's "Java:" line */
    }
    if (jar_has_entry(jar, "slopcraft/forge/EventTransformer.class")) early_transformer(env, "slopcraft.forge.EventTransformer");
    if (!register_natives(env)) {
        snprintf(g_status, sizeof g_status, "the shim jar does not match this client; rebuild it with \"make -C java\"");
        log_warn("forge: the shim jar does not match this client");
        return -2;
    }
    {
        /* the mods' access transformers, before the bridge's classes are loaded: verifying those defines some of
         * vanilla's classes, which a mod's rules must reach first (the full shim only) */
        jclass at = (*env)->FindClass(env, "slopcraft/forge/ModAccessTransformer");
        if (at) {
            jmethodID m = (*env)->GetStaticMethodID(env, at, "installFor", "(Ljava/lang/String;)V");
            if (m) {
                jstring jg = fj_str(env, gamedir);
                (*env)->CallStaticVoidMethod(env, at, m, jg);
                (*env)->DeleteLocalRef(env, jg);
            }
            fj_check(env, "ModAccessTransformer.installFor");
            (*env)->DeleteLocalRef(env, at);
        } else {
            (*env)->ExceptionClear(env);
        }
    }
    {
        /* the coremods and tweakers (FML's CoreModManager, LaunchWrapper's tweak loop), as early as FML loads them:
         * their transformers must see vanilla's classes defined, which the bridge's classes start doing */
        jclass cm = (*env)->FindClass(env, "slopcraft/forge/Coremods");
        jmethodID m = cm ? (*env)->GetStaticMethodID(env, cm, "installFor", "(Ljava/lang/String;)V") : NULL;
        if (m) {
            jstring jg = fj_str(env, gamedir);
            (*env)->CallStaticVoidMethod(env, cm, m, jg);
            (*env)->DeleteLocalRef(env, jg);
            fj_check(env, "Coremods.installFor");
        } else {
            (*env)->ExceptionClear(env);         /* an older shim loads them with the mods */
        }
        if (cm) (*env)->DeleteLocalRef(env, cm);
    }
    if (g_forge_bridge_install) g_forge_bridge_install(env);
    snprintf(g_status, sizeof g_status, "the Forge layer failed to start; see the log");
    jclass host = (*env)->FindClass(env, "slopcraft/forge/Host");
    if (!host) { fj_check(env, "finding slopcraft.forge.Host"); return -2; }
    g_host = (jclass)(*env)->NewGlobalRef(env, host);
    (*env)->DeleteLocalRef(env, host);

    jmethodID boot = (*env)->GetStaticMethodID(env, g_host, "boot", "(Ljava/lang/String;Ljava/lang/String;)I");
    if (!boot) { fj_check(env, "Host.boot"); return -2; }
    jstring jg = fj_str(env, gamedir), jr = fj_str(env, root);
    jint n = (*env)->CallStaticIntMethod(env, g_host, boot, jg, jr);
    (*env)->DeleteLocalRef(env, jg);
    (*env)->DeleteLocalRef(env, jr);
    if (fj_check(env, "Host.boot")) return -2;
    if (n < 0) return -2;
    g_status[0] = 0;                 /* the jars are the Forge layer's now, and the mods screen lists them */
    g_booted = 1;
    read_mod_list(env);
    /* Say so. A Forge mod that loads silently cannot be told apart from one that did not load at all, and the
     * main menu's Mods screen lists the same mods this counted. */
    for (int i = 0; i < g_mod_count; i++) {
        char id[96], name[128], ver[64], state[192];
        mod_field(g_mod_lines[i], 0, id, sizeof id);
        mod_field(g_mod_lines[i], 1, name, sizeof name);
        mod_field(g_mod_lines[i], 2, ver, sizeof ver);
        mod_field(g_mod_lines[i], 6, state, sizeof state);
        log_info("forge:   %s %s (%s): %s", id, ver, name, state);
    }
    log_info("forge: %d mod(s) from %s/mods (main menu -> Mods for the list)", (int)n, gamedir);
    return (int)n;
}

void (*g_forge_loaded_hook)(JNIEnv *env);

/* the states a mod may have reached only now (errored during init, or at load complete) belong on the mods screen */
static void reread_mod_list(JNIEnv *env) {
    for (int i = 0; i < g_mod_count; i++) free(g_mod_lines[i]);
    free(g_mod_lines);
    g_mod_lines = NULL;
    g_mod_count = 0;
    read_mod_list(env);
}

void forge_finish_loading(void) {
    if (!g_booted || !g_host) return;
    JNIEnv *env = fj_get_env();
    if (!env) return;
    jmethodID m = (*env)->GetStaticMethodID(env, g_host, "finishLoading", "()V");
    if (!m) { fj_check(env, "Host.finishLoading"); return; }
    (*env)->CallStaticVoidMethod(env, g_host, m);
    fj_check(env, "Host.finishLoading");
    if (g_forge_loaded_hook) g_forge_loaded_hook(env);   /* what the bridge reads once the mods have loaded */
    reread_mod_list(env);
}

/* FMLClientHandler.finishMinecraftLoading -> Loader.loadingComplete: FMLLoadCompleteEvent - after the engine's model
 * bake, as Forge's mods meet their models baked there (Host.loadingComplete) - and the "Loading" bar comes off the
 * loading screen */
void forge_loading_complete(void) {
    if (!g_booted || !g_host) return;
    JNIEnv *env = fj_get_env();
    if (!env) return;
    jmethodID m = (*env)->GetStaticMethodID(env, g_host, "loadingComplete", "()V");
    if (!m) { (*env)->ExceptionClear(env); return; }    /* a shim from before it */
    (*env)->CallStaticVoidMethod(env, g_host, m);
    fj_check(env, "Host.loadingComplete");
    reread_mod_list(env);
}

/* What the loading screen asks before forge_boot runs: whether it is going to start a JVM - the settings allow it,
 * there are jars in mods/ and there is a shim jar - which is when FML's splash is shown rather than vanilla's. Java
 * itself is not looked for here: a machine without it is found out (and told) by forge_boot a moment later. */
int forge_will_boot(const char *root, const char *gamedir) {
    struct settings s;
    settings_load(&s, gamedir);
    if (!s.enabled || !mods_present(gamedir)) return 0;
    return find_jar(&s, root, gamedir, g_jar, sizeof g_jar);
}

/* The shim jar forge_will_boot found, or "" (the loading screen reads FML's anvil out of it) */
const char *forge_shim_jar(void) { return g_jar; }

/* SplashProgress.drawMemoryBar's numbers: Runtime.maxMemory, totalMemory and freeMemory, in bytes. 0 while there is
 * no JVM. The loading screen's own thread asks for every frame it draws (gui_splash.c), and is attached to the JVM
 * by the first call (fj_get_env); it is the one caller while the mods load, so the lookups below are made once, by
 * whichever thread asks first. */
int forge_memory(long long *max, long long *total, long long *free_bytes) {
    static jclass rt_class;
    static jmethodID get_rt, m_max, m_total, m_free;
    if (!fj_env) return 0;
    JNIEnv *env = fj_get_env();
    if (!env) return 0;
    if (!rt_class) {
        jclass c = (*env)->FindClass(env, "java/lang/Runtime");
        if (!c) { (*env)->ExceptionClear(env); return 0; }
        rt_class = (jclass)(*env)->NewGlobalRef(env, c);
        (*env)->DeleteLocalRef(env, c);
        get_rt = (*env)->GetStaticMethodID(env, rt_class, "getRuntime", "()Ljava/lang/Runtime;");
        m_max = (*env)->GetMethodID(env, rt_class, "maxMemory", "()J");
        m_total = (*env)->GetMethodID(env, rt_class, "totalMemory", "()J");
        m_free = (*env)->GetMethodID(env, rt_class, "freeMemory", "()J");
        if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    }
    if (!get_rt || !m_max || !m_total || !m_free) return 0;
    jobject rt = (*env)->CallStaticObjectMethod(env, rt_class, get_rt);
    if (!rt) { (*env)->ExceptionClear(env); return 0; }
    *max = (long long)(*env)->CallLongMethod(env, rt, m_max);
    *total = (long long)(*env)->CallLongMethod(env, rt, m_total);
    *free_bytes = (long long)(*env)->CallLongMethod(env, rt, m_free);
    (*env)->DeleteLocalRef(env, rt);
    if ((*env)->ExceptionCheck(env)) { (*env)->ExceptionClear(env); return 0; }
    return 1;
}

/* the loading screen's thread, before it ends: the JVM forgets it (a thread that was never attached is left alone) */
void forge_thread_detach(void) {
    JNIEnv *env = NULL;
    if (!fj_vm || thread_is_client()) return;
    if ((*fj_vm)->GetEnv(fj_vm, (void **)&env, JNI_VERSION_1_8) == JNI_OK) fj_detach_thread();
}

void forge_shutdown(void) {
    if (!g_booted) return;
    g_booted = 0;
    fj_shutdown();
}

int forge_mod_count(void) { return g_mod_count; }

/* Host.haltReport, once: FML's error screen's lines (forge.h) */
int forge_halt_report(const char *const **lines) {
    static char **report;
    static int count = -1;
    if (count < 0) {
        count = 0;
        JNIEnv *env = g_booted && g_host ? fj_get_env() : NULL;
        jmethodID m = env ? (*env)->GetStaticMethodID(env, g_host, "haltReport", "()[Ljava/lang/String;") : NULL;
        if (env && !m) (*env)->ExceptionClear(env);          /* a shim from before it */
        jobjectArray a = m ? (jobjectArray)(*env)->CallStaticObjectMethod(env, g_host, m) : NULL;
        if (env && fj_check(env, "Host.haltReport")) a = NULL;
        if (a) {
            jsize n = (*env)->GetArrayLength(env, a);
            report = (char **)xcalloc((size_t)n + 1, sizeof *report);
            for (jsize i = 0; i < n; i++) {
                jstring s = (jstring)(*env)->GetObjectArrayElement(env, a, i);
                report[i] = fj_cstr_dup(env, s);
                if (s) (*env)->DeleteLocalRef(env, s);
            }
            count = (int)n;
            (*env)->DeleteLocalRef(env, a);
        }
    }
    if (lines) *lines = (const char *const *)report;
    return count;
}

const char *forge_status(void) { return g_status[0] ? g_status : NULL; }

const char *forge_mod_line(int i) {
    return (i >= 0 && i < g_mod_count) ? g_mod_lines[i] : NULL;
}
