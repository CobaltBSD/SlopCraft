/* test_forge.c - the optional Forge compatibility layer, end to end: start a JVM in the client's own process, load
 * a Forge-style mod jar out of a game directory and check that FML's whole lifecycle ran on it.
 *
 * Needs the Java side built first (it is not part of the client's build):
 *   make -C java
 *
 * Build + run from the project root (Git Bash). JH is the Java 8 JDK the build uses (tools/gen/findjdk.sh: the
 * bundled tools/jdk8u504-b01 by default); the JVM the test starts is found the way the client finds one, a Java 8
 * home and nothing else - and JINC picks up both its include/ and the one per-system subdirectory under it that
 * holds jni_md.h (include/win32, include/linux, include/openbsd), so the same two lines work everywhere:
 *   export PATH="$PWD/tools/llvm-mingw-20260908-ucrt-x86_64/bin:$PATH"
 *   export JH=`sh tools/gen/findjdk.sh`
 *   export JOS="win32 linux openbsd netbsd freebsd darwin"
 *   export JINC=`printf -- '-I%s ' "$JH/include"; for o in $JOS; do [ -d "$JH/include/$o" ] && printf -- '-I%s ' "$JH/include/$o"; done`
 *   export SRC="tests/test_forge.c src/forge/forge_main.c src/forge/forge_jvm.c src/util.c src/nbt.c src/compress.c"
 *   clang -std=c99 -O2 -Wall -Wextra -Wno-unused-parameter -Isrc -Itools/deps/include -DFORGE $JINC $SRC \
 *     -o build/test_forge.exe -Ltools/deps/lib -lz && ./build/test_forge.exe
 * On Unix drop -Itools/deps/include, -Ltools/deps/lib and the .exe.
 *
 * The test skips itself, loudly but successfully, when there is no JDK and when build/slopcraft-forge.jar or
 * build/testmods/hellomod.jar is missing: a machine with no Java is exactly the case the layer has to survive. */
#include "../src/forge.h"
#include "../src/util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
char g_jvm_java_version[64];   /* mods.c's, which this test does not link */

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* the stages HelloMod records, in the order FML has to deliver them */
static const char *const EXPECT = "preInit,proxy=client,newRegistry,init,postInit,loadComplete";

static int copy_file(const char *from, const char *to) {
    size_t n = 0;
    uint8_t *d = file_read(from, &n);
    if (!d) return 0;
    int ok = file_write(to, d, n);
    free(d);
    return ok;
}

int main(int argc, char **argv) {
    const char *root = argc > 1 ? argv[1] : ".";
    char path[1024], gamedir[1024], jar[1200];

    snprintf(path, sizeof path, "%s/build/slopcraft-forge.jar", root);
    snprintf(jar, sizeof jar, "%s/build/testmods/hellomod.jar", root);
    if (!file_exists(path) || !file_exists(jar)) {
        printf("SKIP test_forge: run \"make -C java\" first (no %s)\n", file_exists(path) ? jar : path);
        return 0;
    }

    /* a game directory of our own, never the player's: the layer only ever reads mods/ and writes config/ */
    snprintf(gamedir, sizeof gamedir, "%s/build/testforge", root);
    snprintf(path, sizeof path, "%s/mods", gamedir);
    dir_create_all(path);
    snprintf(path, sizeof path, "%s/mods/hellomod.jar", gamedir);
    CHECK(copy_file(jar, path));
    /* Loader.disableRequestedMods: a second mod, switched off by FML's own file - listed as DISABLED, never
     * constructed, and not counted among the loaded */
    char stub[1200];
    snprintf(stub, sizeof stub, "%s/build/testmods/stubtest.jar", root);
    int with_off = file_exists(stub);
    snprintf(path, sizeof path, "%s/mods/stubtest.jar", gamedir);
    if (with_off) CHECK(copy_file(stub, path)); else remove(path);
    /* a stale result from an earlier run must not be able to pass the test */
    snprintf(path, sizeof path, "%s/config", gamedir);
    dir_create_all(path);
    snprintf(path, sizeof path, "%s/config/hellomod-stages.txt", gamedir);
    remove(path);
    snprintf(path, sizeof path, "%s/config/fmlModState.properties", gamedir);
    const char *states = "# FML's file of mod states\nstubtest=false\nhellomod=true\n";
    CHECK(file_write(path, states, strlen(states)));

    int n = forge_boot(root, gamedir);
    if (n == -1) {
        /* no Java, or a JVM that would not start: the one outcome that is not a failure */
        printf("SKIP test_forge: no usable JVM (see the warning above)\n");
        return 0;
    }
    CHECK(n == 1);
    if (n != 1) { fprintf(stderr, "test_forge: %d mod(s) loaded, expected 1\n", n); return 1; }

    /* the mods screen sees it between preInit and init, with its mcmod.info metadata, and the switched-off one after
     * it */
    CHECK(forge_mod_count() == 1 + with_off);
    const char *line = forge_mod_line(0);
    CHECK(line && !strncmp(line, "hellomod\tHello Mod\t1.0.0\t", 25));
    CHECK(line && strstr(line, "\tloaded\t") != NULL);
    if (with_off) {
        const char *off = forge_mod_line(1);
        CHECK(off && !strncmp(off, "stubtest\t", 9) && strstr(off, "\tdisabled\t") != NULL);
    }
    CHECK(forge_mod_line(1 + with_off) == NULL && forge_mod_line(-1) == NULL);

    forge_finish_loading();
    forge_loading_complete();         /* the client calls it after its model bake: FMLLoadCompleteEvent */

    /* what the mod itself recorded: every callback, in order, including the injected @Mod.Instance and the client
     * side of its @SidedProxy */
    size_t len = 0;
    snprintf(path, sizeof path, "%s/config/hellomod-stages.txt", gamedir);
    char *got = (char *)file_read(path, &len);
    CHECK(got != NULL);
    if (got) {
        CHECK(!strcmp(got, EXPECT));
        if (strcmp(got, EXPECT)) fprintf(stderr, "test_forge: stages \"%s\", expected \"%s\"\n", got, EXPECT);
        free(got);
    }

    /* still one mod, still loaded: nothing threw during init, IMC, postInit or loadComplete */
    CHECK(forge_mod_count() == 1 + with_off);
    line = forge_mod_line(0);
    CHECK(line && strstr(line, "\tloaded\t") != NULL);
    if (line && !strstr(line, "\tloaded\t")) fprintf(stderr, "test_forge: %s\n", line);

    forge_shutdown();
    /* after shutdown the layer is inert rather than dangerous */
    forge_finish_loading();

    printf(fails ? "test_forge: %d failure(s)\n" : "test_forge: ok\n", fails);
    return fails ? 1 : 0;
}
