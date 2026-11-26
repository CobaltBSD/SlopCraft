/* png.c - PNG decoding to 8-bit RGBA and RGBA encoding, on libpng.
 *
 * This is the one place in the client where a parser is handed bytes chosen by somebody else - a zip resource pack,
 * a server-sent map or a downloaded server icon - and decides how much memory to allocate from them, so it is the
 * second strongest case after the crypto for letting a library that has been fuzzed for two decades do it. The
 * contract is 8-bit RGBA out, NULL on failure, whatever the file's colour type, bit depth or interlacing was. PNG
 * output is not compared against vanilla anywhere (it is screenshots, maps and the window icon, and vanilla writes
 * those with ImageIO), so the encoder is free to differ; tests/test_core.c round trips an image through both halves
 * and decodes every PNG in resources/. libpng is required: the Makefile fails the build without it.
 *
 * libspng is optional (SC_HAVE_SPNG: the Makefile's probe finds it in build/deps, which "make fastlibs" builds, or on
 * Unix as the system's package) and decodes first when it is there: it is several times quicker than libpng per
 * image, most of which is libpng's per-image set-up on vanilla's 16x16 textures, and build/deps' inflates with
 * zlib-ng. Its RGBA8 output with tRNS applied
 * is the same pixels as the libpng transforms below give - every colour type and bit depth, palette, tRNS and
 * Adam7 alike, which tests/test_png.c checks on every PNG in resources/, in the mod corpus and on generated
 * images of each kind. Gamma and sBIT are left alone by both (spng applies them only when asked). Anything spng
 * refuses is handed to libpng as before, so a file that loaded still loads; libpng also stays the encoder. */
#include "util.h"
#include <stdlib.h>
#include <string.h>

#include <png.h>
#include <setjmp.h>
#ifdef SC_HAVE_SPNG
#ifdef _WIN32
#define SPNG_STATIC     /* build/deps' libspng.a; without this spng.h declares DLL imports */
#endif
#include <spng.h>
#endif

typedef struct { const uint8_t *p; size_t len, pos; } PngSrc;

static void png_src_read(png_structp png, png_bytep out, size_t n) {
    PngSrc *s = (PngSrc *)png_get_io_ptr(png);
    if (n > s->len - s->pos) png_error(png, "truncated PNG");
    memcpy(out, s->p + s->pos, n);
    s->pos += n;
}

static void png_sink_write(png_structp png, png_bytep d, size_t n) { buf_push((Buf *)png_get_io_ptr(png), d, n); }
static void png_sink_flush(png_structp png) { (void)png; }

/* libpng warns about plenty that this client does not care about (iCCP profiles in vanilla's textures, for one).
 * Failures are reported by the return value, so neither handler says anything. */
static void png_quiet(png_structp png, png_const_charp msg) { (void)png; (void)msg; }

static uint8_t *png_decode_libpng(const uint8_t *data, size_t len, int *pw, int *ph) {
    png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, png_quiet, png_quiet);
    if (!png) return NULL;
    png_infop info = png_create_info_struct(png);
    if (!info) { png_destroy_read_struct(&png, NULL, NULL); return NULL; }
    uint8_t * volatile rgba = NULL;
    png_bytep * volatile rows = NULL;
    if (setjmp(png_jmpbuf(png))) {
        free((void *)rows);
        free((void *)rgba);
        png_destroy_read_struct(&png, &info, NULL);
        return NULL;
    }
    PngSrc src = {data, len, 0};
    png_set_read_fn(png, &src, png_src_read);
    /* Resource packs in the wild contain files with a bad chunk CRC; keeping libpng's bounds checks but not its
     * CRC strictness means those still load, as they did when this file decoded PNGs itself. */
    png_set_crc_action(png, PNG_CRC_QUIET_USE, PNG_CRC_QUIET_USE);
    png_read_info(png, info);
    png_uint_32 w = 0, h = 0;
    int depth = 0, ctype = 0;
    png_get_IHDR(png, info, &w, &h, &depth, &ctype, NULL, NULL, NULL);
    if (w == 0 || h == 0 || w > 16384 || h > 16384) png_error(png, "implausible dimensions");
    /* The transforms that turn any of the six colour types into the 8-bit RGBA this function promises, including
     * "a 16-bit sample becomes its high byte" and "n bits scale to 0..255". */
    if (ctype == PNG_COLOR_TYPE_PALETTE) png_set_palette_to_rgb(png);
    if (ctype == PNG_COLOR_TYPE_GRAY && depth < 8) png_set_expand_gray_1_2_4_to_8(png);
    if (png_get_valid(png, info, PNG_INFO_tRNS)) png_set_tRNS_to_alpha(png);
    if (depth == 16) png_set_strip_16(png);
    if (ctype == PNG_COLOR_TYPE_GRAY || ctype == PNG_COLOR_TYPE_GRAY_ALPHA) png_set_gray_to_rgb(png);
    png_set_filler(png, 0xFF, PNG_FILLER_AFTER);     /* no-op once tRNS has already produced an alpha channel */
    png_set_interlace_handling(png);                 /* Adam7 */
    png_read_update_info(png, info);
    if (png_get_rowbytes(png, info) != (size_t)w * 4) png_error(png, "not RGBA after transforms");
    rgba = xcalloc((size_t)w * h, 4);
    rows = xmalloc(sizeof(png_bytep) * (size_t)h);
    for (png_uint_32 y = 0; y < h; y++) rows[y] = (png_bytep)rgba + (size_t)y * w * 4;
    png_read_image(png, rows);
    free((void *)rows);
    png_destroy_read_struct(&png, &info, NULL);
    *pw = (int)w;
    *ph = (int)h;
    return (uint8_t *)rgba;
}

#ifdef SC_HAVE_SPNG
/* The same contract on libspng. CRC errors are ignored in critical and ancillary chunks alike, as the libpng path
 * does (PNG_CRC_QUIET_USE); with SPNG_CRC_USE for critical chunks spng also skips the zlib stream's Adler-32, which
 * libpng only ever reports as a warning at the end of the image. The 16384 limit is the libpng path's. */
static uint8_t *png_decode_spng(const uint8_t *data, size_t len, int *pw, int *ph) {
    spng_ctx *ctx = spng_ctx_new(0);
    if (!ctx) return NULL;
    uint8_t *rgba = NULL;
    struct spng_ihdr ihdr;
    size_t size = 0;
    if (spng_set_crc_action(ctx, SPNG_CRC_USE, SPNG_CRC_USE) || spng_set_png_buffer(ctx, data, len) ||
        spng_get_ihdr(ctx, &ihdr) || ihdr.width == 0 || ihdr.height == 0 || ihdr.width > 16384 ||
        ihdr.height > 16384 || spng_decoded_image_size(ctx, SPNG_FMT_RGBA8, &size) ||
        size != (size_t)ihdr.width * ihdr.height * 4) {
        spng_ctx_free(ctx);
        return NULL;
    }
    rgba = xmalloc(size);
    if (spng_decode_image(ctx, rgba, size, SPNG_FMT_RGBA8, SPNG_DECODE_TRNS)) {
        free(rgba);
        spng_ctx_free(ctx);
        return NULL;
    }
    spng_ctx_free(ctx);
    *pw = (int)ihdr.width;
    *ph = (int)ihdr.height;
    return rgba;
}
#endif

uint8_t *png_decode(const uint8_t *data, size_t len, int *pw, int *ph) {
    if (len < 8 || png_sig_cmp((png_const_bytep)data, 0, 8)) return NULL;
#ifdef SC_HAVE_SPNG
    uint8_t *rgba = png_decode_spng(data, len, pw, ph);
    if (rgba) return rgba;
#endif
    return png_decode_libpng(data, len, pw, ph);
}

int png_write(const char *path, const uint8_t *rgba, int w, int h) {
    if (w <= 0 || h <= 0) return 0;
    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, png_quiet, png_quiet);
    if (!png) return 0;
    png_infop info = png_create_info_struct(png);
    if (!info) { png_destroy_write_struct(&png, NULL); return 0; }
    /* The bytes are collected in memory and written with file_write, rather than handing libpng a FILE *: on
     * Windows the library may have been built against a different C runtime than the client, and a FILE * does not
     * survive that boundary. */
    Buf out = {0};
    png_bytep * volatile rows = NULL;
    if (setjmp(png_jmpbuf(png))) {
        free((void *)rows);
        buf_free(&out);
        png_destroy_write_struct(&png, &info);
        return 0;
    }
    png_set_write_fn(png, &out, png_sink_write, png_sink_flush);
    png_set_IHDR(png, info, (png_uint_32)w, (png_uint_32)h, 8, PNG_COLOR_TYPE_RGB_ALPHA,
                 PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    png_write_info(png, info);
    rows = xmalloc(sizeof(png_bytep) * (size_t)h);
    for (int y = 0; y < h; y++) rows[y] = (png_bytep)(uintptr_t)(rgba + (size_t)y * (size_t)w * 4);
    png_write_image(png, rows);
    png_write_end(png, info);
    free((void *)rows);
    png_destroy_write_struct(&png, &info);
    int ok = file_write(path, out.data, out.len);
    buf_free(&out);
    return ok;
}
