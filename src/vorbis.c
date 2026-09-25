/* vorbis.c - Ogg Vorbis decoding, on Xiph's own libvorbisfile.
 *
 * Sound is the one subsystem with no byte-for-byte obligation anywhere: vanilla decodes Ogg with jorbis and nothing
 * in this tree compares samples with it, so tests/test_vorbis.c checks properties (channel count, sample rate,
 * decoded length against the granule position, no NaNs, sane RMS and peak, streaming equal to one-shot) rather than
 * bytes. What this file adds on top of the library is the memory-buffer plumbing and the small API in vorbis.h that
 * the sound system speaks. libvorbisfile is required, for the same reason libpng is: a resource pack is a zip a
 * stranger wrote, and its .ogg files reach this code. The Makefile fails the build without it. */
#include "vorbis.h"
#include <stdlib.h>
#include <string.h>

#include <vorbis/codec.h>
#include <vorbis/vorbisfile.h>

struct VorbisFile {
    OggVorbis_File ov;
    const uint8_t *data;
    size_t len, pos;
    uint8_t *owned;          /* freed on close when the caller handed the buffer over */
    int channels, rate;
    int opened;
};

/* ov_callbacks over a memory buffer, with fread/fseek/ftell semantics. */
static size_t mem_read(void *ptr, size_t size, size_t nmemb, void *src) {
    VorbisFile *v = (VorbisFile *)src;
    size_t want = size * nmemb, avail = v->len - v->pos;
    if (!size) return 0;
    if (want > avail) want = avail - avail % size;
    memcpy(ptr, v->data + v->pos, want);
    v->pos += want;
    return want / size;
}

static int mem_seek(void *src, ogg_int64_t off, int whence) {
    VorbisFile *v = (VorbisFile *)src;
    ogg_int64_t base = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? (ogg_int64_t)v->pos : (ogg_int64_t)v->len;
    ogg_int64_t p = base + off;
    if (p < 0 || p > (ogg_int64_t)v->len) return -1;
    v->pos = (size_t)p;
    return 0;
}

static long mem_tell(void *src) { return (long)((VorbisFile *)src)->pos; }
static int mem_close(void *src) { (void)src; return 0; }

VorbisFile *vorbis_open(const uint8_t *data, size_t len, int take_ownership, int *err) {
    if (err) *err = VORBIS_OK;
    /* The capture pattern is checked here rather than left to the library, so that the error codes this function
     * promises stay the ones it promised: "not an Ogg at all" is a different answer from "an Ogg, but not Vorbis". */
    if (!data || len < 4 || memcmp(data, "OggS", 4) != 0) {
        if (err) *err = VORBIS_ERR_NOT_OGG;
        if (take_ownership) free((void *)(uintptr_t)data);
        return NULL;
    }
    VorbisFile *v = calloc(1, sizeof *v);
    if (!v) {
        if (err) *err = VORBIS_ERR_NOMEM;
        if (take_ownership) free((void *)(uintptr_t)data);
        return NULL;
    }
    v->data = data;
    v->len = len;
    if (take_ownership) v->owned = (uint8_t *)(uintptr_t)data;
    ov_callbacks cb;
    cb.read_func = mem_read;
    cb.seek_func = mem_seek;
    cb.tell_func = mem_tell;
    cb.close_func = mem_close;
    int r = ov_open_callbacks(v, &v->ov, NULL, 0, cb);
    if (r < 0) {
        if (err) *err = r == OV_ENOTVORBIS ? VORBIS_ERR_NOT_VORBIS
                      : r == OV_EBADHEADER || r == OV_EVERSION ? VORBIS_ERR_BAD_HEADER
                      : r == OV_EFAULT ? VORBIS_ERR_NOMEM : VORBIS_ERR_NOT_OGG;
        free(v->owned);
        free(v);
        return NULL;
    }
    v->opened = 1;
    vorbis_info *vi = ov_info(&v->ov, -1);
    if (!vi || vi->channels <= 0 || vi->rate <= 0) {
        if (err) *err = VORBIS_ERR_BAD_HEADER;
        vorbis_close(v);
        return NULL;
    }
    v->channels = vi->channels;
    v->rate = (int)vi->rate;
    return v;
}

void vorbis_close(VorbisFile *vf) {
    if (!vf) return;
    if (vf->opened) ov_clear(&vf->ov);
    free(vf->owned);
    free(vf);
}

int vorbis_channels(const VorbisFile *vf) { return vf ? vf->channels : 0; }
int vorbis_sample_rate(const VorbisFile *vf) { return vf ? vf->rate : 0; }

int64_t vorbis_total_frames(const VorbisFile *vf) {
    if (!vf) return -1;
    ogg_int64_t n = ov_pcm_total((OggVorbis_File *)&vf->ov, -1);
    return n < 0 ? -1 : (int64_t)n;
}

void vorbis_rewind(VorbisFile *vf) {
    if (vf) ov_pcm_seek(&vf->ov, 0);
}

/* OV_HOLE means a corrupt or missing page: libvorbisfile resynchronises and the next call succeeds, so a few are
 * skipped rather than treated as the end. Any other negative, and 0, end the stream. */
#define VORBIS_HOLE_RETRIES 64

int vorbis_read_float(VorbisFile *vf, float *out, int max_frames) {
    if (!vf || max_frames <= 0) return 0;
    int got = 0, ch = vf->channels, holes = 0;
    while (got < max_frames) {
        float **pcm = NULL;
        int bs = 0;
        long n = ov_read_float(&vf->ov, &pcm, max_frames - got, &bs);
        if (n == OV_HOLE && holes++ < VORBIS_HOLE_RETRIES) continue;
        if (n <= 0) break;
        for (int c = 0; c < ch; c++)
            for (long i = 0; i < n; i++) out[((size_t)got + (size_t)i) * (size_t)ch + (size_t)c] = pcm[c][i];
        got += (int)n;
    }
    return got;
}

int vorbis_read_s16(VorbisFile *vf, int16_t *out, int max_frames) {
    if (!vf || max_frames <= 0) return 0;
    int got = 0, ch = vf->channels, holes = 0;
    while (got < max_frames) {
        int bs = 0;
        /* little endian, 16 bit, signed - the interleaved layout this function returns */
        long n = ov_read(&vf->ov, (char *)(out + (size_t)got * (size_t)ch),
                         (int)((max_frames - got) * ch * 2), 0, 2, 1, &bs);
        if (n == OV_HOLE && holes++ < VORBIS_HOLE_RETRIES) continue;
        if (n <= 0) break;
        got += (int)(n / (ch * 2));
    }
    return got;
}


/* ================================================================== one-shot decoding
 * decode_all speaks only the public API above, so it knows nothing about the library behind it. */

static void *decode_all(const uint8_t *data, size_t len, int *channels, int *rate, int64_t *frames, int as_float) {
    VorbisFile *vf = vorbis_open(data, len, 0, NULL);
    if (!vf) return NULL;
    int ch = vorbis_channels(vf);
    int64_t granule = vorbis_total_frames(vf);
    size_t ssz = as_float ? sizeof(float) : sizeof(int16_t);
    int64_t cap = granule > 0 && granule < (1ll << 31) ? granule + 4096 : 65536;
    size_t total = 0;
    void *buf = malloc((size_t)cap * (size_t)ch * ssz);
    if (!buf) { vorbis_close(vf); return NULL; }
    for (;;) {
        if ((int64_t)total + 4096 > cap) {
            cap *= 2;
            void *nb = realloc(buf, (size_t)cap * (size_t)ch * ssz);
            if (!nb) { free(buf); vorbis_close(vf); return NULL; }
            buf = nb;
        }
        int got = as_float ? vorbis_read_float(vf, (float *)buf + total * (size_t)ch, 4096)
                           : vorbis_read_s16(vf, (int16_t *)buf + total * (size_t)ch, 4096);
        if (got <= 0) break;
        total += (size_t)got;
    }
    if (channels) *channels = ch;
    if (rate) *rate = vorbis_sample_rate(vf);
    if (frames) *frames = (int64_t)total;
    vorbis_close(vf);
    return buf;
}

int16_t *vorbis_decode_s16(const uint8_t *data, size_t len, int *channels, int *rate, int64_t *frames) {
    return (int16_t *)decode_all(data, len, channels, rate, frames, 0);
}

float *vorbis_decode_float(const uint8_t *data, size_t len, int *channels, int *rate, int64_t *frames) {
    return (float *)decode_all(data, len, channels, rate, frames, 1);
}
