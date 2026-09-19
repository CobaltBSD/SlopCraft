/* test_core.c - smoke tests for the dependency-free core against real game files. */
#include "../src/util.h"
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

int main(int argc, char **argv) {
    const char *root = argc > 1 ? argv[1] : ".";
    char path[1024];

    snprintf(path, sizeof path, "%s/libraries/com/mojang/minecraft/1.12.2/minecraft-1.12.2-client.jar", root);
    Zip *z = zip_open(path);
    CHECK(z != NULL);
    if (z) {
        printf("jar entries: %d\n", z->count);
        size_t n;
        uint8_t *png = zip_read(z, "assets/minecraft/textures/blocks/grass_side.png", &n);
        CHECK(png != NULL);
        int w, h;
        uint8_t *rgba = png ? png_decode(png, n, &w, &h) : NULL;
        CHECK(rgba && w == 16 && h == 16);
        if (rgba) printf("grass_side 16x16 px0 = %d,%d,%d,%d\n", rgba[0], rgba[1], rgba[2], rgba[3]);
        free(rgba); free(png);

        /* decode every png in the jar */
        int ok = 0, total = 0;
        for (int i = 0; i < z->count; i++) {
            const char *nm = z->entries[i].name;
            size_t l = strlen(nm);
            if (l > 4 && !strcmp(nm + l - 4, ".png")) {
                total++;
                uint8_t *d = zip_read(z, nm, &n);
                uint8_t *img = d ? png_decode(d, n, &w, &h) : NULL;
                if (img) ok++; else fprintf(stderr, "png failed: %s\n", nm);
                free(img); free(d);
            }
        }
        printf("png decoded %d/%d\n", ok, total);
        CHECK(ok == total);

        int jok = 0, jtotal = 0;
        for (int i = 0; i < z->count; i++) {
            const char *nm = z->entries[i].name;
            size_t l = strlen(nm);
            if (l > 5 && !strcmp(nm + l - 5, ".json")) {
                jtotal++;
                uint8_t *d = zip_read(z, nm, &n);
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
        zip_close(z);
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

    /* a copy under build/testgame: tests never read or write the real 1.12.2/saves */
    snprintf(path, sizeof path, "%s/build/testgame/saves/halloween/level.dat", root);
    Nbt *lvl = nbt_load_gzip(path);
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
    printf(fails ? "%d FAILURES\n" : "all core tests passed\n", fails);
    return fails != 0;
}
