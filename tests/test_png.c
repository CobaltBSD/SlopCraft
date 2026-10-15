/* test_png.c - png.c's two decoders against each other: libspng (the fast path, SC_HAVE_SPNG) must give the same
 * pixels as libpng with png.c's transforms, for every PNG the client can meet.
 *
 * Three sets of images:
 *   - every .png among the default resources (resources/index.txt, imported from the client jar);
 *   - every .png inside every jar of the mod corpus (the .jar files in tools/modcorpus, through zip.c), which is
 *     where the odd ones are: palette images with and without tRNS, grey, grey+alpha, 16-bit, interlaced;
 *   - generated images of every PNG colour type and bit depth (grey 1/2/4/8/16, RGB 8/16, palette 1/2/4/8, grey+alpha
 *     8/16, RGBA 8/16), each with and without tRNS where the type allows it and each plain and Adam7-interlaced,
 *     written with libpng from random samples (the tRNS key is a colour the image really contains).
 * For each: both decoders refuse it, or both decode it to the same width, height and RGBA bytes. An image spng
 * refuses and libpng decodes is counted, not failed: png_decode hands those to libpng, so they still load as
 * before. A file libpng refuses and spng decodes would be a change in what loads, and fails. The decode times
 * of the two are summed and printed, in this thread's CPU time: that is the speed-up ch. 16 quotes.
 *
 * Build + run from the project root (Git Bash), after "make fastlibs" (sh tools/deps/fastlibs.sh); png.c is
 * included directly for its two internal decoders:
 *   export PATH="$PWD/tools/llvm-mingw-20260908-ucrt-x86_64/bin:$PATH"
 *   clang -std=c99 -O2 -Wall -Wextra -Wno-unused-parameter -Isrc -Itools/deps/include -Ibuild/deps/include \
 *     -DSC_HAVE_SPNG -DSC_HAVE_LIBDEFLATE tests/test_png.c src/util.c src/compress.c src/zip.c \
 *     -o build/test_png.exe -Lbuild/deps/lib -Ltools/deps/lib -lspng -lz-ng -ldeflate -lpng -lz \
 *     && ./build/test_png.exe [root]
 */
#include "../src/png.c"
#include <stdio.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#endif

#ifndef SC_HAVE_SPNG
#error "test_png compares libspng with libpng: build it with -DSC_HAVE_SPNG and -lspng (see the header)"
#endif

static int fails, total, both_ok, both_refused, spng_only_refused;
static double t_spng, t_libpng;
static int kinds_seen[7][17][2];   /* colour type, bit depth, interlaced: what the real files were */

/* The decoders' cost is counted in this thread's own time, not the wall clock's: the machine these numbers come from
 * is shared, and a decode that is preempted halfway would otherwise be charged for whoever ran meanwhile. Windows
 * counts the thread's cycles (QueryThreadCycleTime), Unix its CPU time. */
#ifdef _WIN32
#define COST_UNIT "Mcycles"
static double now(void) {
    ULONG64 c = 0;
    QueryThreadCycleTime(GetCurrentThread(), &c);
    return (double)c / 1e9;   /* printed times 1e3, so as Mcycles */
}
#else
#define COST_UNIT "ms"
static double now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}
#endif

static void compare(const char *what, const uint8_t *d, size_t n) {
    int w1 = 0, h1 = 0, w2 = 0, h2 = 0;
    total++;
    if (n < 8 || png_sig_cmp((png_const_bytep)d, 0, 8)) { both_refused++; return; }
    if (n > 28 && d[25] < 7 && d[24] <= 16) kinds_seen[d[25]][d[24]][d[28] ? 1 : 0]++;
    double a = now();
    uint8_t *s = png_decode_spng(d, n, &w1, &h1);
    double b = now();
    uint8_t *l = png_decode_libpng(d, n, &w2, &h2);
    double c = now();
    t_spng += b - a;
    t_libpng += c - b;
    if (!s && !l) both_refused++;
    else if (!s) { spng_only_refused++; printf("spng refuses, libpng decodes (png_decode falls back): %s\n", what); }
    else if (!l) { fails++; printf("FAIL libpng refuses, spng decodes: %s\n", what); }
    else if (w1 != w2 || h1 != h2) { fails++; printf("FAIL size %dx%d vs %dx%d: %s\n", w1, h1, w2, h2, what); }
    else if (memcmp(s, l, (size_t)w1 * h1 * 4)) {
        size_t i = 0;
        while (s[i] == l[i]) i++;
        fails++;
        printf("FAIL pixels differ at pixel %zu (spng %d,%d,%d,%d libpng %d,%d,%d,%d): %s\n", i / 4,
               s[i / 4 * 4], s[i / 4 * 4 + 1], s[i / 4 * 4 + 2], s[i / 4 * 4 + 3],
               l[i / 4 * 4], l[i / 4 * 4 + 1], l[i / 4 * 4 + 2], l[i / 4 * 4 + 3], what);
    } else both_ok++;
    free(s);
    free(l);
}

/* ---- generated images ---- */
static uint32_t rng = 12345;
static uint32_t rnd(void) { rng = rng * 1103515245u + 12345u; return rng >> 8; }

static void sink(png_structp png, png_bytep d, size_t n) { buf_push((Buf *)png_get_io_ptr(png), d, n); }
static void sink_flush(png_structp png) { (void)png; }

static void generated(int ctype, int depth, int trns, int interlace) {
    int w = 1 + (int)(rnd() % 37), h = 1 + (int)(rnd() % 29);
    int ch = ctype == PNG_COLOR_TYPE_GRAY || ctype == PNG_COLOR_TYPE_PALETTE ? 1
           : ctype == PNG_COLOR_TYPE_GRAY_ALPHA ? 2 : ctype == PNG_COLOR_TYPE_RGB ? 3 : 4;
    int maxv = (1 << depth) - 1;
    int npal = ctype == PNG_COLOR_TYPE_PALETTE ? 1 + (int)(rnd() % (maxv + 1)) : 0;
    if (ctype == PNG_COLOR_TYPE_PALETTE && npal > 256) npal = 256;
    /* samples as integers, then packed per row */
    int *v = malloc(sizeof(int) * (size_t)w * h * ch);
    for (int i = 0; i < w * h * ch; i++)
        v[i] = ctype == PNG_COLOR_TYPE_PALETTE ? (int)(rnd() % npal) : (int)(rnd() % (maxv + 1));
    size_t rowbytes = ((size_t)w * ch * depth + 7) / 8;
    uint8_t *rows = calloc((size_t)h, rowbytes);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w * ch; x++) {
            int s = v[y * w * ch + x];
            uint8_t *r = rows + (size_t)y * rowbytes;
            if (depth == 16) { r[x * 2] = (uint8_t)(s >> 8); r[x * 2 + 1] = (uint8_t)s; }
            else if (depth == 8) r[x] = (uint8_t)s;
            else { int bit = x * depth; r[bit / 8] |= (uint8_t)(s << (8 - depth - bit % 8)); }
        }
    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, png_quiet, png_quiet);
    png_infop info = png_create_info_struct(png);
    Buf out = {0};
    png_bytep *rp = malloc(sizeof(png_bytep) * (size_t)h);
    if (setjmp(png_jmpbuf(png))) { printf("FAIL could not write a generated image\n"); fails++; goto done; }
    png_set_write_fn(png, &out, sink, sink_flush);
    png_set_IHDR(png, info, (png_uint_32)w, (png_uint_32)h, depth, ctype,
                 interlace ? PNG_INTERLACE_ADAM7 : PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT,
                 PNG_FILTER_TYPE_DEFAULT);
    if (ctype == PNG_COLOR_TYPE_PALETTE) {
        png_color pal[256];
        for (int i = 0; i < npal; i++) {
            pal[i].red = (png_byte)rnd();
            pal[i].green = (png_byte)rnd();
            pal[i].blue = (png_byte)rnd();
        }
        png_set_PLTE(png, info, pal, npal);
        if (trns) {
            png_byte a[256];
            int nt = 1 + (int)(rnd() % npal);
            for (int i = 0; i < nt; i++) a[i] = (png_byte)rnd();
            png_set_tRNS(png, info, a, nt, NULL);
        }
    } else if (trns) {
        /* the key is a colour that occurs, so that the transparent case is really exercised */
        png_color_16 key;
        memset(&key, 0, sizeof key);
        int at = (int)(rnd() % (unsigned)(w * h)) * ch;
        if (ctype == PNG_COLOR_TYPE_GRAY) key.gray = (png_uint_16)v[at];
        else { key.red = (png_uint_16)v[at]; key.green = (png_uint_16)v[at + 1]; key.blue = (png_uint_16)v[at + 2]; }
        png_set_tRNS(png, info, NULL, 0, &key);
    }
    png_write_info(png, info);
    for (int y = 0; y < h; y++) rp[y] = rows + (size_t)y * rowbytes;
    png_write_image(png, rp);
    png_write_end(png, info);
    {
        char what[96];
        snprintf(what, sizeof what, "generated type %d depth %d%s%s %dx%d", ctype, depth, trns ? " tRNS" : "",
                 interlace ? " Adam7" : "", w, h);
        compare(what, out.data, out.len);
    }
done:
    png_destroy_write_struct(&png, &info);
    buf_free(&out);
    free(rp); free(rows); free(v);
}

#ifdef _WIN32
static void each_jar(const char *dir, void (*fn)(const char *)) {
    char pat[1024];
    snprintf(pat, sizeof pat, "%s/*.jar", dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        char p[1400];
        snprintf(p, sizeof p, "%s/%s", dir, fd.cFileName);
        fn(p);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}
#else
static void each_jar(const char *dir, void (*fn)(const char *)) {
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        size_t l = strlen(e->d_name);
        if (l < 4 || strcmp(e->d_name + l - 4, ".jar")) continue;
        char p[1400];
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        fn(p);
    }
    closedir(d);
}
#endif

static int jar_pngs;
static void jar(const char *path) {
    Zip *z = zip_open(path);
    if (!z) return;
    for (int i = 0; i < z->count; i++) {
        const char *nm = z->entries[i].name;
        size_t l = strlen(nm);
        if (l < 4 || strcmp(nm + l - 4, ".png")) continue;
        size_t n;
        uint8_t *d = zip_read(z, nm, &n);
        if (!d) continue;
        char what[1400];
        snprintf(what, sizeof what, "%s!%s", path, nm);
        compare(what, d, n);
        jar_pngs++;
        free(d);
    }
    zip_close(z);
}

int main(int argc, char **argv) {
    const char *root = argc > 1 ? argv[1] : ".";
    char path[1024];

    /* generated: every colour type and depth, tRNS where allowed, plain and interlaced; several of each */
    static const int kinds[][2] = {
        {PNG_COLOR_TYPE_GRAY, 1}, {PNG_COLOR_TYPE_GRAY, 2}, {PNG_COLOR_TYPE_GRAY, 4}, {PNG_COLOR_TYPE_GRAY, 8},
        {PNG_COLOR_TYPE_GRAY, 16}, {PNG_COLOR_TYPE_RGB, 8}, {PNG_COLOR_TYPE_RGB, 16}, {PNG_COLOR_TYPE_PALETTE, 1},
        {PNG_COLOR_TYPE_PALETTE, 2}, {PNG_COLOR_TYPE_PALETTE, 4}, {PNG_COLOR_TYPE_PALETTE, 8},
        {PNG_COLOR_TYPE_GRAY_ALPHA, 8}, {PNG_COLOR_TYPE_GRAY_ALPHA, 16}, {PNG_COLOR_TYPE_RGB_ALPHA, 8},
        {PNG_COLOR_TYPE_RGB_ALPHA, 16},
    };
    int gen_before = total;
    for (size_t k = 0; k < sizeof kinds / sizeof kinds[0]; k++) {
        int alpha = kinds[k][0] & PNG_COLOR_MASK_ALPHA;
        for (int trns = 0; trns <= (alpha ? 0 : 1); trns++)
            for (int il = 0; il <= 1; il++)
                for (int rep = 0; rep < 8; rep++) generated(kinds[k][0], kinds[k][1], trns, il);
    }
    printf("generated images: %d\n", total - gen_before);
    memset(kinds_seen, 0, sizeof kinds_seen);
    double ts0 = t_spng, tl0 = t_libpng;

    /* the default resources */
    int res_before = total;
    snprintf(path, sizeof path, "%s/resources/index.txt", root);
    size_t il;
    char *list = (char *)file_read(path, &il);
    if (!list) { printf("FAIL no %s\n", path); fails++; }
    for (char *nm = list ? strtok(list, "\r\n") : NULL; nm; nm = strtok(NULL, "\r\n")) {
        size_t l = strlen(nm), n;
        if (l < 4 || strcmp(nm + l - 4, ".png")) continue;
        char file[1400];
        snprintf(file, sizeof file, "%s/resources/%s", root, nm);
        uint8_t *d = file_read(file, &n);
        if (d) compare(nm, d, n);
        free(d);
    }
    free(list);
    printf("default resources: %d PNGs (spng %.1f " COST_UNIT ", libpng %.1f " COST_UNIT ")\n", total - res_before,
           (t_spng - ts0) * 1e3, (t_libpng - tl0) * 1e3);

    /* the mod corpus' jars */
    snprintf(path, sizeof path, "%s/tools/modcorpus", root);
    each_jar(path, jar);
    printf("mod corpus: %d PNGs\n", jar_pngs);

    printf("the real files by colour type/bit depth (plain + Adam7):");
    for (int c = 0; c < 7; c++)
        for (int b = 0; b <= 16; b++)
            if (kinds_seen[c][b][0] + kinds_seen[c][b][1])
                printf(" %d/%d: %d+%d", c, b, kinds_seen[c][b][0], kinds_seen[c][b][1]);
    printf("\n");
    printf("%d images: %d identical, %d refused by both, %d refused by spng only (libpng decodes them)\n", total,
           both_ok, both_refused, spng_only_refused);
    printf("decode cost: spng %.1f " COST_UNIT ", libpng %.1f " COST_UNIT " (%.2fx)\n", t_spng * 1e3, t_libpng * 1e3,
           t_spng > 0 ? t_libpng / t_spng : 0.0);
    printf(fails ? "%d FAILURES\n" : "all png tests passed\n", fails);
    return fails != 0;
}
