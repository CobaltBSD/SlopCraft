/* vorbis.h - Ogg container + Vorbis I decoder (written from the Xiph specification, no external code).
 * Supports floor 1, residue 0/1/2, lookup type 1/2 codebooks, any channel count and block sizes.
 * Floor 0 streams are detected and rejected (vorbis_open fails with VORBIS_ERR_FLOOR0). */
#ifndef SC_VORBIS_H
#define SC_VORBIS_H

#include <stddef.h>
#include <stdint.h>

typedef struct VorbisFile VorbisFile;

enum {
    VORBIS_OK = 0,
    VORBIS_ERR_NOT_OGG = -1,      /* no Ogg page / bad capture pattern */
    VORBIS_ERR_NOT_VORBIS = -2,   /* first packet is not a Vorbis identification header */
    VORBIS_ERR_BAD_HEADER = -3,   /* malformed / truncated headers */
    VORBIS_ERR_FLOOR0 = -4,       /* floor type 0 is not supported */
    VORBIS_ERR_NOMEM = -5
};

/* Opens an in-memory Ogg Vorbis stream. The data must stay valid while the decoder lives unless
 * take_ownership is non-zero, in which case the decoder free()s it on close.
 * On failure returns NULL and stores an error code in *err (may be NULL). */
VorbisFile *vorbis_open(const uint8_t *data, size_t len, int take_ownership, int *err);
void vorbis_close(VorbisFile *vf);
int  vorbis_channels(const VorbisFile *vf);
int  vorbis_sample_rate(const VorbisFile *vf);
/* Total frame count from the last page's granule position (-1 if unknown). */
int64_t vorbis_total_frames(const VorbisFile *vf);

/* Reads up to max_frames interleaved frames. Returns frames written, 0 at end of stream. */
int vorbis_read_float(VorbisFile *vf, float *out, int max_frames);
int vorbis_read_s16(VorbisFile *vf, int16_t *out, int max_frames);
/* Restarts decoding at the first audio packet. */
void vorbis_rewind(VorbisFile *vf);

/* One-shot decode to malloc'd interleaved s16. Returns NULL on failure. */
int16_t *vorbis_decode_s16(const uint8_t *data, size_t len, int *channels, int *rate, int64_t *frames);
float   *vorbis_decode_float(const uint8_t *data, size_t len, int *channels, int *rate, int64_t *frames);

#endif
