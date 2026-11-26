/* test_core.c - smoke tests for the dependency-free core against real game files.
 *
 * Test world: build/testgame/saves/halloween, a copy of one of the user's own saves (see tests/testworlds.h,
 * which declares it, and tests/testworlds.sh, which makes it). The NBT round trip below wants a level.dat that a
 * real vanilla 1.12.2 client wrote, not one we wrote ourselves, which is the whole reason that world is a copy.
 * This test links only the dependency-free core, so it does not include testworlds.h; the path is spelt out.
 *
 * Build + run from the project root (Git Bash):
 *   export PATH="$PWD/tools/llvm-mingw-20260908-ucrt-x86_64/bin:$PATH"
 *   clang -std=c99 -O2 -Wall -Wextra -Wno-unused-parameter -Isrc -Itools/deps/include tests/test_core.c \
 *     src/util.c src/compress.c src/json.c src/nbt.c src/png.c src/zip.c -o build/test_core.exe \
 *     -Ltools/deps/lib -lpng -lz && ./build/test_core.exe
 */
#include "../src/util.h"
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

int main(int argc, char **argv) {
    const char *root = argc > 1 ? argv[1] : ".";
    char path[1024];

    /* the default resources imported from the client jar (resources/index.txt lists them in the jar's order) */
    snprintf(path, sizeof path, "%s/resources/index.txt", root);
    size_t il;
    char *list = (char *)file_read(path, &il);
    CHECK(list != NULL);
    if (list) {
        size_t n;
        char file[1400];
        snprintf(file, sizeof file, "%s/resources/assets/minecraft/textures/blocks/grass_side.png", root);
        uint8_t *png = file_read(file, &n);
        CHECK(png != NULL);
        int w, h;
        uint8_t *rgba = png ? png_decode(png, n, &w, &h) : NULL;
        CHECK(rgba && w == 16 && h == 16);
        if (rgba) printf("grass_side 16x16 px0 = %d,%d,%d,%d\n", rgba[0], rgba[1], rgba[2], rgba[3]);
        free(rgba); free(png);

        /* decode every png among the default resources */
        int ok = 0, total = 0, files = 0;
        for (char *nm = strtok(list, "\r\n"); nm; nm = strtok(NULL, "\r\n")) {
            files++;
            size_t l = strlen(nm);
            if (l > 4 && !strcmp(nm + l - 4, ".png")) {
                total++;
                snprintf(file, sizeof file, "%s/resources/%s", root, nm);
                uint8_t *d = file_read(file, &n);
                uint8_t *img = d ? png_decode(d, n, &w, &h) : NULL;
                if (img) ok++; else fprintf(stderr, "png failed: %s\n", nm);
                free(img); free(d);
            }
        }
        printf("resource files: %d, png decoded %d/%d\n", files, ok, total);
        CHECK(ok == total);

        int jok = 0, jtotal = 0;
        char *list2 = (char *)file_read(path, &il);   /* strtok consumed the first copy */
        for (char *nm = list2 ? strtok(list2, "\r\n") : NULL; nm; nm = strtok(NULL, "\r\n")) {
            size_t l = strlen(nm);
            if (l > 5 && !strcmp(nm + l - 5, ".json")) {
                jtotal++;
                snprintf(file, sizeof file, "%s/resources/%s", root, nm);
                uint8_t *d = file_read(file, &n);
                JVal *j = d ? json_parse((char *)d) : NULL;
                if (j) jok++; else fprintf(stderr, "json failed: %s\n", nm);
                json_free(j); free(d);
            }
        }
        printf("json parsed %d/%d\n", jok, jtotal);
        CHECK(jok == jtotal);

        /* png round trip */
        uint8_t px[4 * 9];
        for (int i = 0; i < 36; i++) px[i] = (uint8_t)(i * 7);
        CHECK(png_write("test_rt.png", px, 3, 3));
        uint8_t *rd = file_read("test_rt.png", &n);
        uint8_t *back = png_decode(rd, n, &w, &h);
        CHECK(back && w == 3 && h == 3 && !memcmp(back, px, 36));
        free(back); free(rd);
        remove("test_rt.png");
        free(list2);
        free(list);
    }

    /* compression round trip on a large-ish buffer */
    {
        size_t n = 300000, cl, dl;
        uint8_t *src = xmalloc(n);
        uint32_t s = 1;
        for (size_t i = 0; i < n; i++) { s = s * 1103515245u + 12345u; src[i] = (i % 1000 < 500) ? (uint8_t)(i / 7) : (uint8_t)(s >> 24); }
        uint8_t *c = zlib_compress(src, n, &cl);
        uint8_t *d = zlib_decompress(c, cl, &dl);
        CHECK(d && dl == n && !memcmp(d, src, n));
        printf("zlib round trip %zu -> %zu\n", n, cl);
        free(src); free(c); free(d);
    }

    /* a copy under build/testgame: tests never read or write the user's own saves */
    snprintf(path, sizeof path, "%s/build/testgame/saves/halloween/level.dat", root);
    Nbt *lvl = nbt_load_gzip(path);
    if (!lvl)
        fprintf(stderr, "\n*** missing test world: %s\n"
                        "    It is a copy of a save a real vanilla 1.12.2 client wrote (tests/testworlds.h says why).\n"
                        "    Nothing creates it automatically. Run:  SAVES=<your saves folder> sh tests/testworlds.sh\n\n", path);
    CHECK(lvl != NULL);
    if (lvl) {
        Nbt *data = nbt_get(lvl, "Data");
        CHECK(data != NULL);
        printf("LevelName=%s seed=%lld version=%s spawn=%lld,%lld,%lld\n", nbt_string(data, "LevelName", "?"),
               (long long)nbt_int(data, "RandomSeed", 0), nbt_string(nbt_get(data, "Version"), "Name", "?"),
               (long long)nbt_int(data, "SpawnX", 0), (long long)nbt_int(data, "SpawnY", 0), (long long)nbt_int(data, "SpawnZ", 0));
        size_t sl, gl;
        uint8_t *ser = nbt_serialize(lvl, &sl);
        Nbt *again = nbt_parse(ser, sl);
        uint8_t *ser2 = again ? nbt_serialize(again, &gl) : NULL;
        CHECK(ser2 && gl == sl && !memcmp(ser, ser2, sl));
        free(ser); free(ser2); nbt_free(again);
        nbt_free(lvl);
    }

    /* nbt_parse: a list's count is checked against the bytes left before its child array is allocated. A 13-byte
     * file claiming 16M compounds is refused (it used to allocate 128 MB first); a list that fits still parses, and
     * so does an empty list of TAG_End, as vanilla writes one */
    {
        static const uint8_t big[] = {10, 0, 0, 9, 0, 1, 'L', 10, 0, 0xFF, 0xFF, 0xFF, 0};
        CHECK(nbt_parse(big, sizeof big) == NULL);
        static const uint8_t fits[] = {10, 0, 0, 9, 0, 1, 'L', 10, 0, 0, 0, 2, 0, 0, 0};
        Nbt *f = nbt_parse(fits, sizeof fits);
        CHECK(f && nbt_get(f, "L") && nbt_get(f, "L")->count == 2);
        nbt_free(f);
        static const uint8_t ints2[] = {10, 0, 0, 9, 0, 1, 'L', 3, 0, 0, 0, 2, 0, 0, 0, 1, 0, 0, 0, 0, 0};
        CHECK((f = nbt_parse(ints2, sizeof ints2)) != NULL && nbt_get(f, "L")->count == 2);
        nbt_free(f);
        static const uint8_t ints3[] = {10, 0, 0, 9, 0, 1, 'L', 3, 0, 0, 0, 3, 0, 0, 0, 1, 0, 0, 0, 0, 0};
        CHECK(nbt_parse(ints3, sizeof ints3) == NULL);
        static const uint8_t empty_end[] = {10, 0, 0, 9, 0, 1, 'L', 0, 0, 0, 0, 0, 0};
        CHECK((f = nbt_parse(empty_end, sizeof empty_end)) != NULL && nbt_get(f, "L")->count == 0);
        nbt_free(f);
        static const uint8_t end_items[] = {10, 0, 0, 9, 0, 1, 'L', 0, 0, 0, 0, 3, 0};
        CHECK(nbt_parse(end_items, sizeof end_items) == NULL);
    }
    printf(fails ? "%d FAILURES\n" : "all core tests passed\n", fails);
    return fails != 0;
}
