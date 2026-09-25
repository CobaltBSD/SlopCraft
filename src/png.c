/* png.c - PNG decoding to 8-bit RGBA and RGBA encoding, on libpng.
 *
 * This is the one place in the client where a parser is handed bytes chosen by somebody else - a zip resource pack,
 * a server-sent map or a downloaded server icon - and decides how much memory to allocate from them, so it is the
 * second strongest case after the crypto for letting a library that has been fuzzed for two decades do it. The
 * contract is 8-bit RGBA out, NULL on failure, whatever the file's colour type, bit depth or interlacing was. PNG
 * output is not compared against vanilla anywhere (it is screenshots, maps and the window icon, and vanilla writes
 * those with ImageIO), so the encoder is free to differ; tests/test_core.c round trips an image through both halves
 * and decodes every PNG in resources/. libpng is required: the Makefile fails the build without it. */
#include "util.h"
#include <stdlib.h>
#include <string.h>

#include <png.h>
#include <setjmp.h>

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

uint8_t *png_decode(const uint8_t *data, size_t len, int *pw, int *ph) {
    if (len < 8 || png_sig_cmp((png_const_bytep)data, 0, 8)) return NULL;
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
