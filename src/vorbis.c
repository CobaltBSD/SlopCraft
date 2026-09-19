/* vorbis.c - Ogg container parsing and a Vorbis I decoder implemented from the Xiph.org specification.
 *
 * Pipeline per audio packet: mode/window flags -> floor 1 decode per channel -> nonzero propagation through
 * coupling -> residue 0/1/2 decode per submap -> inverse channel coupling -> floor curve synthesis times
 * residue -> inverse MDCT (via DCT-IV computed with an N/4 complex FFT) -> windowing -> overlap-add.
 * The decoder never trusts the stream: every table index and length is validated, reads beyond the end of
 * a packet yield zero bits and set an end-of-packet flag, and truncated pages simply end the stream. */
#include "vorbis.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define FAST_BITS 10
#define FAST_SIZE (1 << FAST_BITS)
#define MAX_VQ_VALUES (1u << 26)

/* ------------------------------------------------------------------------------------------------ */
/* bit reader (LSB first, per Vorbis spec section 2)                                                */

typedef struct {
    const uint8_t *p;
    size_t len, byte;
    uint64_t acc;
    int nb;
    uint64_t consumed;
    int eop;
} BitR;

static void br_init(BitR *b, const uint8_t *p, size_t len) {
    b->p = p; b->len = len; b->byte = 0; b->acc = 0; b->nb = 0; b->consumed = 0; b->eop = 0;
}

static void br_fill(BitR *b) {
    while (b->nb <= 56) {
        uint64_t v = b->byte < b->len ? b->p[b->byte] : 0;
        b->byte++;
        b->acc |= v << b->nb;
        b->nb += 8;
    }
}

static uint32_t br_read(BitR *b, int n) {
    if (n <= 0) return 0;
    br_fill(b);
    uint64_t v = b->acc & ((n >= 64) ? ~0ull : ((1ull << n) - 1));
    b->acc >>= n;
    b->nb -= n;
    b->consumed += (uint64_t)n;
    if (b->consumed > (uint64_t)b->len * 8) b->eop = 1;
    return (uint32_t)v;
}

static void br_skip(BitR *b, int n) { br_read(b, n); }

static int ilog(uint32_t v) {
    int r = 0;
    while (v) { r++; v >>= 1; }
    return r;
}

static float float32_unpack(uint32_t x) {
    uint32_t mantissa = x & 0x1fffff;
    int sign = (x & 0x80000000u) != 0;
    int exponent = (int)((x & 0x7fe00000u) >> 21);
    double m = sign ? -(double)mantissa : (double)mantissa;
    return (float)ldexp(m, exponent - 788);
}

/* ------------------------------------------------------------------------------------------------ */
/* setup structures                                                                                 */

typedef struct {
    int dims, entries;
    int lookup_type;
    float *vq;                    /* entries * dims values, NULL when lookup_type == 0 */
    int32_t fast_entry[FAST_SIZE];/* -1 when code longer than FAST_BITS or unassigned */
    uint8_t fast_len[FAST_SIZE];
    uint32_t *long_code;          /* LSB-first codes longer than FAST_BITS */
    int32_t *long_entry;
    uint8_t *long_len;
    int nlong;
    int single_entry;             /* >= 0: the only used entry (always decodes, consumes single_len bits) */
    int single_len;
    int used;
} Codebook;

typedef struct {
    int partitions;
    uint8_t pclass[32];
    uint8_t cdim[16], csub[16], cmaster[16];
    int16_t subbooks[16][8];
    int multiplier, rangebits, values;
    int X[65];
    uint8_t sorted[65];           /* indices ordered by X */
    uint8_t lowN[65], highN[65];
} Floor1;

typedef struct {
    int type, begin, end, psize, classifications, classbook;
    uint8_t cascade[64];
    int16_t books[64][8];
} Residue;

typedef struct {
    int submaps, coupling_steps;
    uint8_t *mag, *ang;           /* coupling_steps */
    uint8_t *mux;                 /* channels */
    uint8_t sub_floor[16], sub_residue[16];
} Mapping;

typedef struct { int blockflag, mapping; } Mode;

typedef struct {
    int n, M, K;
    float *tw_a_cos, *tw_a_sin;   /* K: pre-twiddle e^{-i pi (4k+1)/(4M)} */
    float *tw_b_cos, *tw_b_sin;   /* K: post-twiddle e^{-i pi k / M} */
    float *fft_cos, *fft_sin;     /* K/2: e^{i 2 pi m / K} */
    int *bitrev;
    float *re, *im, *u;
} Imdct;

/* ------------------------------------------------------------------------------------------------ */
/* Ogg page / packet reader                                                                         */

typedef struct {
    size_t pos;                   /* offset of next page to load */
    int page_loaded;
    size_t page_off;
    int nseg, seg;
    const uint8_t *lace;
    size_t seg_data;
    int64_t granule;
    int flags;
    int last_complete_seg;
    uint32_t serial;
    int have_serial;
    int in_packet;                /* a partial packet is being accumulated across pages */
    int skip_continuation;        /* discard continued data at start of next page */
} OggState;

struct VorbisFile {
    const uint8_t *data;
    size_t len;
    int owns;

    OggState ogg, ogg_audio_start;
    uint8_t *pkt;
    size_t pkt_len, pkt_cap;
    size_t last_page_off;
    int64_t last_granule;

    int channels, rate;
    int bs[2];
    Codebook *books; int nbooks;
    Floor1 *floors; int nfloors;
    Residue *residues; int nresidues;
    Mapping *maps; int nmaps;
    Mode modes[64]; int nmodes;
    Imdct imdct[2];
    float *slope[2];              /* bs[k]/2 window slope values */
    float inv_db[256];

    /* per-channel work buffers */
    float **spec;                 /* bs1/2 residue / spectrum */
    float **pcm;                  /* bs1 windowed block */
    float **prev;                 /* bs1/2 right half of previous block */
    float **out;                  /* bs1/2 pending output */
    int *floor_y;                 /* channels * 65 */
    uint8_t *floor_used;
    uint8_t *no_residue;
    float *interleave;            /* channels * bs1/2 */
    int *classif;                 /* scratch for residue classifications */
    size_t classif_cap;

    int prev_n;                   /* 0 before the first audio packet */
    int out_pos, out_len;
    int64_t samples_out;
    int finished;
    int64_t dbg_packets, dbg_eop, dbg_leftover;
};

/* load the page at or after st->pos with our serial; returns 0 at end of data */
static int ogg_load_page(VorbisFile *vf, OggState *st) {
    const uint8_t *d = vf->data;
    size_t len = vf->len;
    for (;;) {
        size_t p = st->pos;
        /* resync on capture pattern */
        while (p + 4 <= len && !(d[p] == 'O' && d[p + 1] == 'g' && d[p + 2] == 'g' && d[p + 3] == 'S')) p++;
        if (p + 27 > len) return 0;
        if (d[p + 4] != 0) { st->pos = p + 1; continue; }
        int nseg = d[p + 26];
        if (p + 27 + (size_t)nseg > len) return 0;
        size_t body = 0;
        for (int i = 0; i < nseg; i++) body += d[p + 27 + i];
        uint32_t serial = (uint32_t)d[p + 14] | ((uint32_t)d[p + 15] << 8) | ((uint32_t)d[p + 16] << 16) | ((uint32_t)d[p + 17] << 24);
        st->pos = p + 27 + (size_t)nseg + body;
        if (st->have_serial && serial != st->serial) continue;
        if (!st->have_serial) { st->serial = serial; st->have_serial = 1; }
        int64_t g = 0;
        for (int i = 7; i >= 0; i--) g = (g << 8) | d[p + 6 + i];
        st->granule = g;
        st->flags = d[p + 5];
        st->page_off = p;
        st->nseg = nseg;
        st->seg = 0;
        st->lace = d + p + 27;
        st->seg_data = p + 27 + (size_t)nseg;
        st->last_complete_seg = -1;
        for (int i = 0; i < nseg; i++) if (st->lace[i] < 255) st->last_complete_seg = i;
        st->page_loaded = 1;
        /* continuation handling */
        if (st->flags & 1) {
            if (!st->in_packet) st->skip_continuation = 1;
        } else if (st->in_packet) {
            st->in_packet = 0;    /* lost the rest of a packet: drop it */
            vf->pkt_len = 0;
        }
        return 1;
    }
}

static void pkt_append(VorbisFile *vf, const uint8_t *src, size_t n) {
    if (vf->pkt_len + n > vf->pkt_cap) {
        size_t cap = vf->pkt_cap ? vf->pkt_cap : 4096;
        while (cap < vf->pkt_len + n) cap *= 2;
        uint8_t *np = realloc(vf->pkt, cap);
        if (!np) return;
        vf->pkt = np;
        vf->pkt_cap = cap;
    }
    memcpy(vf->pkt + vf->pkt_len, src, n);
    vf->pkt_len += n;
}

/* Returns 1 with packet in *out and *out_len, 0 at end of stream. granule: page granule if this packet is the
 * last one completed on its page, else -1. final: packet completes on an EOS page or on the last page. */
static int ogg_next_packet(VorbisFile *vf, const uint8_t **out, size_t *out_len, int64_t *granule, int *final) {
    OggState *st = &vf->ogg;
    int direct = 0;
    size_t direct_start = 0, direct_len = 0;
    if (!st->in_packet) vf->pkt_len = 0;
    for (;;) {
        if (!st->page_loaded || st->seg >= st->nseg) {
            st->page_loaded = 0;
            if (direct) {             /* packet spans into next page: move collected part into buffer */
                pkt_append(vf, vf->data + direct_start, direct_len);
                direct = 0;
            }
            if (!ogg_load_page(vf, st)) return 0;
            continue;
        }
        int s = st->seg++;
        int lace = st->lace[s];
        size_t start = st->seg_data;
        st->seg_data += (size_t)lace;
        size_t avail = start < vf->len ? vf->len - start : 0;
        if ((size_t)lace > avail) return 0;          /* truncated file */
        if (st->skip_continuation) {
            if (lace < 255) st->skip_continuation = 0;
            continue;
        }
        if (!st->in_packet) {
            st->in_packet = 1;
            vf->pkt_len = 0;
            direct = 1;
            direct_start = start;
            direct_len = 0;
        }
        if (direct) direct_len += (size_t)lace;
        else pkt_append(vf, vf->data + start, (size_t)lace);
        if (lace < 255) {
            st->in_packet = 0;
            int is_last = (s == st->last_complete_seg);
            *granule = is_last ? st->granule : -1;
            *final = is_last && ((st->flags & 4) || st->page_off == vf->last_page_off);
            if (direct) { *out = vf->data + direct_start; *out_len = direct_len; }
            else { *out = vf->pkt; *out_len = vf->pkt_len; }
            return 1;
        }
    }
}

/* ------------------------------------------------------------------------------------------------ */
/* codebooks                                                                                        */

static uint32_t bit_reverse(uint32_t n) {
    n = ((n & 0xAAAAAAAAu) >> 1) | ((n & 0x55555555u) << 1);
    n = ((n & 0xCCCCCCCCu) >> 2) | ((n & 0x33333333u) << 2);
    n = ((n & 0xF0F0F0F0u) >> 4) | ((n & 0x0F0F0F0Fu) << 4);
    n = ((n & 0xFF00FF00u) >> 8) | ((n & 0x00FF00FFu) << 8);
    return (n >> 16) | (n << 16);
}

static int lookup1_values(int entries, int dims) {
    if (dims <= 0 || entries <= 0) return 0;
    int r = (int)floor(pow((double)entries, 1.0 / dims));
    if (r < 0) r = 0;
    for (;;) {                                     /* ensure (r+1)^dims > entries */
        double p = 1; for (int i = 0; i < dims; i++) p *= (r + 1);
        if (p <= entries) r++; else break;
    }
    while (r > 0) {
        double p = 1; for (int i = 0; i < dims; i++) p *= r;
        if (p > entries) r--; else break;
    }
    return r;
}

static void codebook_free(Codebook *c) {
    free(c->vq); free(c->long_code); free(c->long_entry); free(c->long_len);
}

static int codebook_add_code(Codebook *c, uint32_t code_lsb, int entry, int len) {
    if (len <= FAST_BITS) {
        for (uint32_t k = 0; k < (1u << (FAST_BITS - len)); k++) {
            uint32_t idx = code_lsb | (k << len);
            c->fast_entry[idx] = entry;
            c->fast_len[idx] = (uint8_t)len;
        }
    } else {
        c->long_code[c->nlong] = code_lsb;
        c->long_entry[c->nlong] = entry;
        c->long_len[c->nlong] = (uint8_t)len;
        c->nlong++;
    }
    return 1;
}

static int codebook_parse(BitR *b, Codebook *c) {
    memset(c, 0, sizeof *c);
    c->single_entry = -1;
    if (br_read(b, 24) != 0x564342) return 0;
    c->dims = (int)br_read(b, 16);
    c->entries = (int)br_read(b, 24);
    if (b->eop) return 0;
    int ordered = (int)br_read(b, 1);
    uint8_t *lengths = calloc((size_t)(c->entries ? c->entries : 1), 1);
    if (!lengths) return 0;
    if (!ordered) {
        int sparse = (int)br_read(b, 1);
        for (int i = 0; i < c->entries; i++) {
            if (sparse) {
                if (br_read(b, 1)) lengths[i] = (uint8_t)(br_read(b, 5) + 1);
                else lengths[i] = 0;
            } else lengths[i] = (uint8_t)(br_read(b, 5) + 1);
            if (b->eop) { free(lengths); return 0; }
        }
    } else {
        int cur = 0;
        int curlen = (int)br_read(b, 5) + 1;
        while (cur < c->entries) {
            int num = (int)br_read(b, ilog((uint32_t)(c->entries - cur)));
            if (b->eop || curlen > 32 || cur + num > c->entries) { free(lengths); return 0; }
            for (int i = 0; i < num; i++) lengths[cur + i] = (uint8_t)curlen;
            cur += num;
            curlen++;
        }
    }
    /* Huffman codeword assignment */
    int used = 0, first = -1;
    for (int i = 0; i < c->entries; i++) if (lengths[i]) { used++; if (first < 0) first = i; }
    c->used = used;
    for (int i = 0; i < FAST_SIZE; i++) { c->fast_entry[i] = -1; c->fast_len[i] = 0; }
    int nlong = 0;
    for (int i = 0; i < c->entries; i++) if (lengths[i] > FAST_BITS) nlong++;
    if (nlong) {
        c->long_code = malloc((size_t)nlong * sizeof(uint32_t));
        c->long_entry = malloc((size_t)nlong * sizeof(int32_t));
        c->long_len = malloc((size_t)nlong);
        if (!c->long_code || !c->long_entry || !c->long_len) { free(lengths); return 0; }
    }
    if (used == 1) {
        c->single_entry = first;
        c->single_len = lengths[first];
    } else if (used > 1) {
        uint64_t available[33];
        memset(available, 0, sizeof available);
        /* codes are MSB-aligned in a 32 bit word (code bits occupy the top len bits) */
        codebook_add_code(c, 0, first, lengths[first]);
        for (int i = 1; i <= lengths[first]; i++) available[i] = 1ull << (32 - i);
        for (int i = first + 1; i < c->entries; i++) {
            int z = lengths[i];
            if (!z) continue;
            int y = z;
            while (z > 0 && !available[z]) z--;
            if (z == 0) { free(lengths); return 0; }  /* overspecified */
            uint64_t res = available[z];
            available[z] = 0;
            uint32_t code_lsb = bit_reverse((uint32_t)res);
            if (y < 32) code_lsb &= (1u << y) - 1;
            codebook_add_code(c, code_lsb, i, y);
            if (z != y) for (int k = y; k > z; k--) available[k] = res + (1ull << (32 - k));
        }
    }
    free(lengths);

    c->lookup_type = (int)br_read(b, 4);
    if (c->lookup_type == 1 || c->lookup_type == 2) {
        float minv = float32_unpack(br_read(b, 32));
        float delta = float32_unpack(br_read(b, 32));
        int value_bits = (int)br_read(b, 4) + 1;
        int seq = (int)br_read(b, 1);
        uint64_t nvals = c->lookup_type == 1 ? (uint64_t)lookup1_values(c->entries, c->dims)
                                             : (uint64_t)c->entries * (uint64_t)c->dims;
        if (b->eop || c->dims == 0 || nvals > MAX_VQ_VALUES || (uint64_t)c->entries * c->dims > MAX_VQ_VALUES) return 0;
        uint32_t *mult = malloc((size_t)(nvals ? nvals : 1) * sizeof(uint32_t));
        if (!mult) return 0;
        for (uint64_t i = 0; i < nvals; i++) mult[i] = br_read(b, value_bits);
        if (b->eop) { free(mult); return 0; }
        c->vq = malloc((size_t)c->entries * (size_t)c->dims * sizeof(float) + 1);
        if (!c->vq) { free(mult); return 0; }
        for (int e = 0; e < c->entries; e++) {
            float last = 0;
            float *v = c->vq + (size_t)e * (size_t)c->dims;
            if (c->lookup_type == 1) {
                uint64_t div = 1;
                for (int j = 0; j < c->dims; j++) {
                    uint64_t off = nvals ? ((uint64_t)e / div) % nvals : 0;
                    float val = nvals ? (float)mult[off] * delta + minv + last : minv + last;
                    v[j] = val;
                    if (seq) last = val;
                    div *= nvals ? nvals : 1;
                    if (div > 0xffffffffull) div = 0xffffffffull;
                }
            } else {
                for (int j = 0; j < c->dims; j++) {
                    float val = (float)mult[(size_t)e * (size_t)c->dims + (size_t)j] * delta + minv + last;
                    v[j] = val;
                    if (seq) last = val;
                }
            }
        }
        free(mult);
    } else if (c->lookup_type != 0) {
        return 0;
    }
    return !b->eop;
}

/* decode one entry number, -1 on error / end of packet */
static int cb_decode(BitR *b, const Codebook *c) {
    if (c->single_entry >= 0) {
        br_skip(b, c->single_len);
        return b->eop ? -1 : c->single_entry;
    }
    if (!c->used) return -1;
    br_fill(b);
    uint32_t bits = (uint32_t)b->acc;
    int e = c->fast_entry[bits & (FAST_SIZE - 1)];
    if (e >= 0) {
        br_skip(b, c->fast_len[bits & (FAST_SIZE - 1)]);
        return b->eop ? -1 : e;
    }
    for (int i = 0; i < c->nlong; i++) {
        int l = c->long_len[i];
        uint32_t mask = l >= 32 ? 0xffffffffu : ((1u << l) - 1);
        if ((bits & mask) == c->long_code[i]) {
            br_skip(b, l);
            return b->eop ? -1 : c->long_entry[i];
        }
    }
    b->eop = 1;
    return -1;
}

/* ------------------------------------------------------------------------------------------------ */
/* inverse MDCT                                                                                     */

static void imdct_free(Imdct *m) {
    free(m->tw_a_cos); free(m->tw_a_sin); free(m->tw_b_cos); free(m->tw_b_sin);
    free(m->fft_cos); free(m->fft_sin); free(m->bitrev); free(m->re); free(m->im); free(m->u);
    memset(m, 0, sizeof *m);
}

static int imdct_init(Imdct *m, int n) {
    memset(m, 0, sizeof *m);
    m->n = n; m->M = n / 2; m->K = n / 4;
    int K = m->K, M = m->M;
    m->tw_a_cos = malloc((size_t)K * sizeof(float)); m->tw_a_sin = malloc((size_t)K * sizeof(float));
    m->tw_b_cos = malloc((size_t)K * sizeof(float)); m->tw_b_sin = malloc((size_t)K * sizeof(float));
    m->fft_cos = malloc((size_t)K * sizeof(float)); m->fft_sin = malloc((size_t)K * sizeof(float));
    m->bitrev = malloc((size_t)K * sizeof(int));
    m->re = malloc((size_t)K * sizeof(float)); m->im = malloc((size_t)K * sizeof(float));
    m->u = malloc((size_t)M * sizeof(float));
    if (!m->tw_a_cos || !m->tw_a_sin || !m->tw_b_cos || !m->tw_b_sin || !m->fft_cos || !m->fft_sin || !m->bitrev ||
        !m->re || !m->im || !m->u) { imdct_free(m); return 0; }
    for (int k = 0; k < K; k++) {
        double a = M_PI * (4.0 * k + 1.0) / (4.0 * M);
        m->tw_a_cos[k] = (float)cos(a); m->tw_a_sin[k] = (float)sin(a);
        double bb = M_PI * k / M;
        m->tw_b_cos[k] = (float)cos(bb); m->tw_b_sin[k] = (float)sin(bb);
        double f = 2.0 * M_PI * k / K;
        m->fft_cos[k] = (float)cos(f); m->fft_sin[k] = (float)sin(f);
    }
    int bits = ilog((uint32_t)K) - 1;
    for (int k = 0; k < K; k++) m->bitrev[k] = bits > 0 ? (int)(bit_reverse((uint32_t)k) >> (32 - bits)) : 0;
    return 1;
}

/* in: M = n/2 coefficients, out: n samples. y[i] = sum_k X[k] cos(2pi/n (i + 1/2 + n/4)(k + 1/2)) */
static void imdct(Imdct *m, const float *in, float *out) {
    int K = m->K, M = m->M, n = m->n;
    float *re = m->re, *im = m->im, *u = m->u;
    for (int k = 0; k < K; k++) {
        float a = in[2 * k], b = in[M - 1 - 2 * k];
        float c = m->tw_a_cos[k], s = m->tw_a_sin[k];
        int r = m->bitrev[k];
        re[r] = a * c + b * s;
        im[r] = b * c - a * s;
    }
    /* forward FFT, kernel e^{-i 2 pi k n / K} */
    for (int size = 2; size <= K; size <<= 1) {
        int half = size >> 1, tstep = K / size;
        for (int i = 0; i < K; i += size) {
            for (int j = 0; j < half; j++) {
                float wr = m->fft_cos[j * tstep], wi = -m->fft_sin[j * tstep];
                int p = i + j, q = p + half;
                float vr = re[q] * wr - im[q] * wi;
                float vi = re[q] * wi + im[q] * wr;
                re[q] = re[p] - vr; im[q] = im[p] - vi;
                re[p] += vr; im[p] += vi;
            }
        }
    }
    for (int k = 0; k < K; k++) {
        float c = m->tw_b_cos[k], s = m->tw_b_sin[k];
        float vr = re[k] * c + im[k] * s;
        float vi = im[k] * c - re[k] * s;
        u[2 * k] = vr;
        u[M - 1 - 2 * k] = -vi;
    }
    int half = M / 2;
    for (int i = 0; i < n; i++) {
        int mm = i + half;
        if (mm < M) out[i] = u[mm];
        else if (mm < 2 * M) out[i] = -u[2 * M - 1 - mm];
        else out[i] = -u[mm - 2 * M];
    }
}

/* test hook: compares the fast IMDCT against the O(n^2) definition; returns max abs error */
double vorbis_imdct_selftest(int n);
double vorbis_imdct_selftest(int n) {
    Imdct m;
    if (!imdct_init(&m, n)) return 1e9;
    int M = n / 2;
    float *in = malloc((size_t)M * sizeof(float)), *out = malloc((size_t)n * sizeof(float));
    uint32_t seed = 12345;
    for (int i = 0; i < M; i++) { seed = seed * 1664525u + 1013904223u; in[i] = (float)((seed >> 8) / 16777216.0 - 0.5); }
    imdct(&m, in, out);
    double maxerr = 0;
    for (int i = 0; i < n; i++) {
        double acc = 0;
        for (int k = 0; k < M; k++) acc += in[k] * cos(2.0 * M_PI / n * (i + 0.5 + n / 4.0) * (k + 0.5));
        double e = fabs(acc - out[i]);
        if (e > maxerr) maxerr = e;
    }
    free(in); free(out); imdct_free(&m);
    return maxerr;
}

/* ------------------------------------------------------------------------------------------------ */
/* header parsing                                                                                   */

static int parse_floor1(VorbisFile *vf, BitR *b, Floor1 *f) {
    memset(f, 0, sizeof *f);
    f->partitions = (int)br_read(b, 5);
    int maxclass = -1;
    for (int i = 0; i < f->partitions; i++) {
        f->pclass[i] = (uint8_t)br_read(b, 4);
        if (f->pclass[i] > maxclass) maxclass = f->pclass[i];
    }
    for (int c = 0; c <= maxclass; c++) {
        f->cdim[c] = (uint8_t)(br_read(b, 3) + 1);
        f->csub[c] = (uint8_t)br_read(b, 2);
        if (f->csub[c]) {
            f->cmaster[c] = (uint8_t)br_read(b, 8);
            if (f->cmaster[c] >= vf->nbooks) return 0;
        }
        for (int j = 0; j < (1 << f->csub[c]); j++) {
            f->subbooks[c][j] = (int16_t)((int)br_read(b, 8) - 1);
            if (f->subbooks[c][j] >= vf->nbooks) return 0;
        }
    }
    f->multiplier = (int)br_read(b, 2) + 1;
    f->rangebits = (int)br_read(b, 4);
    f->X[0] = 0;
    f->X[1] = 1 << f->rangebits;
    f->values = 2;
    for (int i = 0; i < f->partitions; i++) {
        int c = f->pclass[i];
        for (int j = 0; j < f->cdim[c]; j++) {
            if (f->values >= 65) return 0;
            f->X[f->values++] = (int)br_read(b, f->rangebits);
        }
    }
    if (b->eop) return 0;
    /* sort (insertion, stable) */
    for (int i = 0; i < f->values; i++) f->sorted[i] = (uint8_t)i;
    for (int i = 1; i < f->values; i++) {
        uint8_t t = f->sorted[i];
        int j = i - 1;
        while (j >= 0 && f->X[f->sorted[j]] > f->X[t]) { f->sorted[j + 1] = f->sorted[j]; j--; }
        f->sorted[j + 1] = t;
    }
    for (int i = 2; i < f->values; i++) {
        int low = 0, high = 1, lx = -1, hx = 1 << 30;
        for (int j = 0; j < i; j++) {
            if (f->X[j] < f->X[i] && f->X[j] > lx) { lx = f->X[j]; low = j; }
            if (f->X[j] > f->X[i] && f->X[j] < hx) { hx = f->X[j]; high = j; }
        }
        f->lowN[i] = (uint8_t)low;
        f->highN[i] = (uint8_t)high;
    }
    return 1;
}

static int parse_setup(VorbisFile *vf, BitR *b) {
    vf->nbooks = (int)br_read(b, 8) + 1;
    vf->books = calloc((size_t)vf->nbooks, sizeof(Codebook));
    if (!vf->books) return VORBIS_ERR_NOMEM;
    for (int i = 0; i < vf->nbooks; i++)
        if (!codebook_parse(b, &vf->books[i])) { vf->nbooks = i + 1; return VORBIS_ERR_BAD_HEADER; }

    int ntime = (int)br_read(b, 6) + 1;
    for (int i = 0; i < ntime; i++) if (br_read(b, 16) != 0) return VORBIS_ERR_BAD_HEADER;

    vf->nfloors = (int)br_read(b, 6) + 1;
    vf->floors = calloc((size_t)vf->nfloors, sizeof(Floor1));
    if (!vf->floors) return VORBIS_ERR_NOMEM;
    for (int i = 0; i < vf->nfloors; i++) {
        int type = (int)br_read(b, 16);
        if (type == 0) return VORBIS_ERR_FLOOR0;
        if (type != 1) return VORBIS_ERR_BAD_HEADER;
        if (!parse_floor1(vf, b, &vf->floors[i])) return VORBIS_ERR_BAD_HEADER;
    }

    vf->nresidues = (int)br_read(b, 6) + 1;
    vf->residues = calloc((size_t)vf->nresidues, sizeof(Residue));
    if (!vf->residues) return VORBIS_ERR_NOMEM;
    for (int i = 0; i < vf->nresidues; i++) {
        Residue *r = &vf->residues[i];
        r->type = (int)br_read(b, 16);
        if (r->type > 2) return VORBIS_ERR_BAD_HEADER;
        r->begin = (int)br_read(b, 24);
        r->end = (int)br_read(b, 24);
        r->psize = (int)br_read(b, 24) + 1;
        r->classifications = (int)br_read(b, 6) + 1;
        r->classbook = (int)br_read(b, 8);
        if (r->classbook >= vf->nbooks) return VORBIS_ERR_BAD_HEADER;
        if (vf->books[r->classbook].dims < 1) return VORBIS_ERR_BAD_HEADER;
        for (int j = 0; j < r->classifications; j++) {
            int high = 0, low = (int)br_read(b, 3);
            if (br_read(b, 1)) high = (int)br_read(b, 5);
            r->cascade[j] = (uint8_t)(high * 8 + low);
        }
        for (int j = 0; j < r->classifications; j++) {
            for (int k = 0; k < 8; k++) {
                if (r->cascade[j] & (1 << k)) {
                    int bk = (int)br_read(b, 8);
                    if (bk >= vf->nbooks || !vf->books[bk].vq || vf->books[bk].dims < 1) return VORBIS_ERR_BAD_HEADER;
                    r->books[j][k] = (int16_t)bk;
                } else r->books[j][k] = -1;
            }
        }
        if (b->eop) return VORBIS_ERR_BAD_HEADER;
    }

    vf->nmaps = (int)br_read(b, 6) + 1;
    vf->maps = calloc((size_t)vf->nmaps, sizeof(Mapping));
    if (!vf->maps) return VORBIS_ERR_NOMEM;
    for (int i = 0; i < vf->nmaps; i++) {
        Mapping *m = &vf->maps[i];
        if (br_read(b, 16) != 0) return VORBIS_ERR_BAD_HEADER;
        m->submaps = br_read(b, 1) ? (int)br_read(b, 4) + 1 : 1;
        m->mux = calloc((size_t)vf->channels, 1);
        if (!m->mux) return VORBIS_ERR_NOMEM;
        if (br_read(b, 1)) {
            m->coupling_steps = (int)br_read(b, 8) + 1;
            m->mag = malloc((size_t)m->coupling_steps);
            m->ang = malloc((size_t)m->coupling_steps);
            if (!m->mag || !m->ang) return VORBIS_ERR_NOMEM;
            int bits = ilog((uint32_t)(vf->channels - 1));
            for (int j = 0; j < m->coupling_steps; j++) {
                int mg = (int)br_read(b, bits), an = (int)br_read(b, bits);
                if (mg == an || mg >= vf->channels || an >= vf->channels) return VORBIS_ERR_BAD_HEADER;
                m->mag[j] = (uint8_t)mg; m->ang[j] = (uint8_t)an;
            }
        }
        if (br_read(b, 2) != 0) return VORBIS_ERR_BAD_HEADER;
        if (m->submaps > 1) {
            for (int c = 0; c < vf->channels; c++) {
                m->mux[c] = (uint8_t)br_read(b, 4);
                if (m->mux[c] >= m->submaps) return VORBIS_ERR_BAD_HEADER;
            }
        }
        for (int s = 0; s < m->submaps; s++) {
            br_skip(b, 8);
            int fl = (int)br_read(b, 8), rs = (int)br_read(b, 8);
            if (fl >= vf->nfloors || rs >= vf->nresidues) return VORBIS_ERR_BAD_HEADER;
            m->sub_floor[s] = (uint8_t)fl; m->sub_residue[s] = (uint8_t)rs;
        }
    }

    vf->nmodes = (int)br_read(b, 6) + 1;
    for (int i = 0; i < vf->nmodes; i++) {
        vf->modes[i].blockflag = (int)br_read(b, 1);
        if (br_read(b, 16) != 0 || br_read(b, 16) != 0) return VORBIS_ERR_BAD_HEADER;
        vf->modes[i].mapping = (int)br_read(b, 8);
        if (vf->modes[i].mapping >= vf->nmaps) return VORBIS_ERR_BAD_HEADER;
    }
    if (!br_read(b, 1) || b->eop) return VORBIS_ERR_BAD_HEADER;
    return VORBIS_OK;
}

static float **alloc_2d(int rows, int cols) {
    float **p = calloc((size_t)rows, sizeof(float *));
    if (!p) return NULL;
    for (int i = 0; i < rows; i++) {
        p[i] = calloc((size_t)cols, sizeof(float));
        if (!p[i]) return p;  /* checked by caller via last row */
    }
    return p;
}

static void free_2d(float **p, int rows) {
    if (!p) return;
    for (int i = 0; i < rows; i++) free(p[i]);
    free(p);
}

void vorbis_close(VorbisFile *vf) {
    if (!vf) return;
    if (vf->books) for (int i = 0; i < vf->nbooks; i++) codebook_free(&vf->books[i]);
    free(vf->books);
    free(vf->floors);
    free(vf->residues);
    if (vf->maps) for (int i = 0; i < vf->nmaps; i++) { free(vf->maps[i].mux); free(vf->maps[i].mag); free(vf->maps[i].ang); }
    free(vf->maps);
    imdct_free(&vf->imdct[0]);
    imdct_free(&vf->imdct[1]);
    free(vf->slope[0]); free(vf->slope[1]);
    free_2d(vf->spec, vf->channels); free_2d(vf->pcm, vf->channels);
    free_2d(vf->prev, vf->channels); free_2d(vf->out, vf->channels);
    free(vf->floor_y); free(vf->floor_used); free(vf->no_residue); free(vf->interleave); free(vf->classif);
    free(vf->pkt);
    if (vf->owns) free((void *)vf->data);
    free(vf);
}

static void find_last_page(VorbisFile *vf) {
    vf->last_page_off = (size_t)-1;
    vf->last_granule = -1;
    const uint8_t *d = vf->data;
    if (vf->len < 27) return;
    for (size_t p = vf->len - 27 + 1; p-- > 0;) {
        if (d[p] == 'O' && d[p + 1] == 'g' && d[p + 2] == 'g' && d[p + 3] == 'S' && d[p + 4] == 0) {
            uint32_t serial = (uint32_t)d[p + 14] | ((uint32_t)d[p + 15] << 8) | ((uint32_t)d[p + 16] << 16) | ((uint32_t)d[p + 17] << 24);
            if (serial != vf->ogg.serial) continue;
            int64_t g = 0;
            for (int i = 7; i >= 0; i--) g = (g << 8) | d[p + 6 + i];
            vf->last_page_off = p;
            vf->last_granule = g;
            return;
        }
    }
}

VorbisFile *vorbis_open(const uint8_t *data, size_t len, int take_ownership, int *err) {
    int e = VORBIS_OK;
    if (err) *err = VORBIS_OK;
    VorbisFile *vf = calloc(1, sizeof *vf);
    if (!vf) { if (err) *err = VORBIS_ERR_NOMEM; if (take_ownership) free((void *)data); return NULL; }
    vf->data = data; vf->len = len; vf->owns = take_ownership;
    vf->last_page_off = (size_t)-1;

    const uint8_t *pk; size_t pl; int64_t gr; int fin;
    BitR b;
    /* identification header */
    if (len < 4 || memcmp(data, "OggS", 4) != 0) { e = VORBIS_ERR_NOT_OGG; goto fail; }
    if (!ogg_next_packet(vf, &pk, &pl, &gr, &fin)) { e = VORBIS_ERR_BAD_HEADER; goto fail; }
    if (pl < 30 || pk[0] != 1 || memcmp(pk + 1, "vorbis", 6) != 0) { e = VORBIS_ERR_NOT_VORBIS; goto fail; }
    br_init(&b, pk + 7, pl - 7);
    if (br_read(&b, 32) != 0) { e = VORBIS_ERR_BAD_HEADER; goto fail; }
    vf->channels = (int)br_read(&b, 8);
    vf->rate = (int)br_read(&b, 32);
    br_skip(&b, 32); br_skip(&b, 32); br_skip(&b, 32);
    int e0 = (int)br_read(&b, 4), e1 = (int)br_read(&b, 4);
    if (!br_read(&b, 1) || b.eop) { e = VORBIS_ERR_BAD_HEADER; goto fail; }
    if (vf->channels < 1 || vf->rate < 1 || e0 < 6 || e0 > 13 || e1 < 6 || e1 > 13 || e0 > e1) { e = VORBIS_ERR_BAD_HEADER; goto fail; }
    vf->bs[0] = 1 << e0; vf->bs[1] = 1 << e1;

    /* comment header */
    if (!ogg_next_packet(vf, &pk, &pl, &gr, &fin)) { e = VORBIS_ERR_BAD_HEADER; goto fail; }
    if (pl < 7 || pk[0] != 3 || memcmp(pk + 1, "vorbis", 6) != 0) { e = VORBIS_ERR_BAD_HEADER; goto fail; }

    /* setup header */
    if (!ogg_next_packet(vf, &pk, &pl, &gr, &fin)) { e = VORBIS_ERR_BAD_HEADER; goto fail; }
    if (pl < 7 || pk[0] != 5 || memcmp(pk + 1, "vorbis", 6) != 0) { e = VORBIS_ERR_BAD_HEADER; goto fail; }
    br_init(&b, pk + 7, pl - 7);
    e = parse_setup(vf, &b);
    if (e != VORBIS_OK) goto fail;

    vf->ogg_audio_start = vf->ogg;
    find_last_page(vf);

    /* tables and buffers */
    for (int k = 0; k < 2; k++) {
        if (!imdct_init(&vf->imdct[k], vf->bs[k])) { e = VORBIS_ERR_NOMEM; goto fail; }
        int h = vf->bs[k] / 2;
        vf->slope[k] = malloc((size_t)h * sizeof(float));
        if (!vf->slope[k]) { e = VORBIS_ERR_NOMEM; goto fail; }
        for (int i = 0; i < h; i++) {
            double s = sin((i + 0.5) / h * M_PI / 2);
            vf->slope[k][i] = (float)sin(M_PI / 2 * s * s);
        }
    }
    for (int i = 0; i < 256; i++) vf->inv_db[i] = (float)pow(10.0, (i - 255) * 0.546875 / 20.0);
    {
        int ch = vf->channels, h1 = vf->bs[1] / 2;
        vf->spec = alloc_2d(ch, h1); vf->pcm = alloc_2d(ch, vf->bs[1]);
        vf->prev = alloc_2d(ch, h1); vf->out = alloc_2d(ch, h1);
        vf->floor_y = malloc((size_t)ch * 65 * sizeof(int));
        vf->floor_used = malloc((size_t)ch);
        vf->no_residue = malloc((size_t)ch);
        vf->interleave = malloc((size_t)ch * (size_t)h1 * sizeof(float));
        if (!vf->spec || !vf->pcm || !vf->prev || !vf->out || !vf->spec[ch - 1] || !vf->pcm[ch - 1] ||
            !vf->prev[ch - 1] || !vf->out[ch - 1] || !vf->floor_y || !vf->floor_used || !vf->no_residue || !vf->interleave) {
            e = VORBIS_ERR_NOMEM; goto fail;
        }
    }
    return vf;
fail:
    if (err) *err = e;
    vorbis_close(vf);
    return NULL;
}

int vorbis_channels(const VorbisFile *vf) { return vf ? vf->channels : 0; }
int vorbis_sample_rate(const VorbisFile *vf) { return vf ? vf->rate : 0; }
int64_t vorbis_total_frames(const VorbisFile *vf) { return vf ? vf->last_granule : -1; }

void vorbis_rewind(VorbisFile *vf) {
    if (!vf) return;
    vf->ogg = vf->ogg_audio_start;
    vf->pkt_len = 0;
    vf->prev_n = 0;
    vf->out_pos = vf->out_len = 0;
    vf->samples_out = 0;
    vf->finished = 0;
}

/* ------------------------------------------------------------------------------------------------ */
/* audio packet decode                                                                              */

/* returns 1 if the floor is in use, 0 if unused */
static int floor1_decode(VorbisFile *vf, BitR *b, const Floor1 *f, int *Y) {
    static const int ranges[4] = {256, 128, 86, 64};
    if (!br_read(b, 1)) return 0;
    int range = ranges[f->multiplier - 1];
    int rbits = ilog((uint32_t)(range - 1));
    Y[0] = (int)br_read(b, rbits);
    Y[1] = (int)br_read(b, rbits);
    int off = 2;
    for (int i = 0; i < f->partitions; i++) {
        int c = f->pclass[i];
        int cdim = f->cdim[c], cbits = f->csub[c];
        int csub = (1 << cbits) - 1;
        int cval = 0;
        if (cbits) {
            cval = cb_decode(b, &vf->books[f->cmaster[c]]);
            if (cval < 0) return 0;
        }
        for (int j = 0; j < cdim; j++) {
            int book = f->subbooks[c][cval & csub];
            cval >>= cbits;
            if (book >= 0) {
                int v = cb_decode(b, &vf->books[book]);
                if (v < 0) return 0;
                Y[off + j] = v;
            } else Y[off + j] = 0;
        }
        off += cdim;
    }
    return !b->eop;
}

static int render_point(int x0, int y0, int x1, int y1, int x) {
    int dy = y1 - y0, adx = x1 - x0, ady = abs(dy);
    if (adx == 0) return y0;
    int err = ady * (x - x0);
    int off = err / adx;
    return dy < 0 ? y0 - off : y0 + off;
}

static void render_line(int x0, int y0, int x1, int y1, float *v, int limit, const float *inv_db) {
    if (x1 <= x0 || x0 >= limit) return;
    int dy = y1 - y0, adx = x1 - x0, ady = abs(dy);
    int base = dy / adx;
    int sy = dy < 0 ? base - 1 : base + 1;
    int x = x0, y = y0, err = 0;
    ady -= abs(base) * adx;
    v[x] *= inv_db[y < 0 ? 0 : y > 255 ? 255 : y];
    if (x1 > limit) x1 = limit;
    for (x = x0 + 1; x < x1; x++) {
        err += ady;
        if (err >= adx) { err -= adx; y += sy; } else y += base;
        v[x] *= inv_db[y < 0 ? 0 : y > 255 ? 255 : y];
    }
}

/* floor curve synthesis, multiplied into spectrum v (length n2) */
static void floor1_apply(VorbisFile *vf, const Floor1 *f, int *Y, float *v, int n2) {
    static const int ranges[4] = {256, 128, 86, 64};
    int range = ranges[f->multiplier - 1];
    int fy[65];
    uint8_t step2[65];
    step2[0] = step2[1] = 1;
    fy[0] = Y[0]; fy[1] = Y[1];
    for (int i = 2; i < f->values; i++) {
        int lo = f->lowN[i], hi = f->highN[i];
        int pred = render_point(f->X[lo], fy[lo], f->X[hi], fy[hi], f->X[i]);
        int val = Y[i];
        int highroom = range - pred, lowroom = pred;
        int room = (highroom < lowroom ? highroom : lowroom) * 2;
        if (val) {
            step2[lo] = step2[hi] = 1;
            step2[i] = 1;
            if (val >= room) {
                if (highroom > lowroom) fy[i] = val - lowroom + pred;
                else fy[i] = pred - val + highroom - 1;
            } else {
                if (val & 1) fy[i] = pred - (val + 1) / 2;
                else fy[i] = pred + val / 2;
            }
        } else {
            step2[i] = 0;
            fy[i] = pred;
        }
    }
    int mult = f->multiplier;
    int lx = 0, ly = fy[f->sorted[0]] * mult, hx = 0, hy = 0;
    for (int s = 1; s < f->values; s++) {
        int i = f->sorted[s];
        if (step2[i]) {
            hy = fy[i] * mult;
            hx = f->X[i];
            render_line(lx, ly, hx, hy, v, n2, vf->inv_db);
            lx = hx; ly = hy;
        }
    }
    if (hx < n2) render_line(hx, hy, n2, hy, v, n2, vf->inv_db);
}

static void residue_decode(VorbisFile *vf, BitR *b, const Residue *r, float **vecs, int ch, const uint8_t *dnd, int n2) {
    const Codebook *cbook = &vf->books[r->classbook];
    int cw = cbook->dims;
    int actual = r->type == 2 ? n2 * ch : n2;
    int lbeg = r->begin < actual ? r->begin : actual;
    int lend = r->end < actual ? r->end : actual;
    int to_read = lend - lbeg;
    if (to_read <= 0) return;
    int parts = to_read / r->psize;
    if (parts <= 0) return;
    int nvec = r->type == 2 ? 1 : ch;
    int vlen = actual;
    size_t need = (size_t)nvec * (size_t)(parts + cw);
    if (need > vf->classif_cap) {
        int *nc = realloc(vf->classif, need * sizeof(int));
        if (!nc) return;
        vf->classif = nc;
        vf->classif_cap = need;
    }
    int *cls = vf->classif;
    float *vv[256];
    uint8_t skip[256];
    if (r->type == 2) {
        int any = 0;
        for (int c = 0; c < ch; c++) if (!dnd[c]) any = 1;
        if (!any) return;
        memset(vf->interleave, 0, (size_t)actual * sizeof(float));
        vv[0] = vf->interleave;
        skip[0] = 0;
    } else {
        for (int c = 0; c < ch; c++) { vv[c] = vecs[c]; skip[c] = dnd[c]; }
    }
    for (int pass = 0; pass < 8; pass++) {
        int pc = 0;
        while (pc < parts) {
            if (pass == 0) {
                for (int j = 0; j < nvec; j++) {
                    if (skip[j]) continue;
                    int temp = cb_decode(b, cbook);
                    if (temp < 0) goto done;
                    for (int i = cw - 1; i >= 0; i--) {
                        cls[j * (parts + cw) + i + pc] = temp % r->classifications;
                        temp /= r->classifications;
                    }
                }
            }
            for (int i = 0; i < cw && pc < parts; i++, pc++) {
                for (int j = 0; j < nvec; j++) {
                    if (skip[j]) continue;
                    int vqclass = cls[j * (parts + cw) + pc];
                    int book = r->books[vqclass][pass];
                    if (book < 0) continue;
                    const Codebook *bk = &vf->books[book];
                    int dims = bk->dims;
                    int off = lbeg + pc * r->psize;
                    float *v = vv[j];
                    if (r->type == 0) {
                        int step = r->psize / dims;
                        for (int k = 0; k < step; k++) {
                            int e = cb_decode(b, bk);
                            if (e < 0) goto done;
                            const float *t = bk->vq + (size_t)e * (size_t)dims;
                            for (int d = 0; d < dims; d++) {
                                int idx = off + k + d * step;
                                if (idx < vlen) v[idx] += t[d];
                            }
                        }
                    } else {
                        int k = 0;
                        while (k < r->psize) {
                            int e = cb_decode(b, bk);
                            if (e < 0) goto done;
                            const float *t = bk->vq + (size_t)e * (size_t)dims;
                            for (int d = 0; d < dims && k < r->psize; d++, k++) {
                                int idx = off + k;
                                if (idx < vlen) v[idx] += t[d];
                            }
                        }
                    }
                }
            }
        }
    }
done:
    if (r->type == 2) {
        float *il = vf->interleave;
        for (int i = 0; i < n2; i++)
            for (int c = 0; c < ch; c++) vecs[c][i] = il[i * ch + c];
    }
}

/* decodes one audio packet; returns number of output frames placed in vf->out (may be 0), -1 to skip */
static int decode_packet(VorbisFile *vf, const uint8_t *pk, size_t pl) {
    BitR b;
    br_init(&b, pk, pl);
    if (br_read(&b, 1) != 0) return -1;
    int mode_i = (int)br_read(&b, ilog((uint32_t)(vf->nmodes - 1)));
    if (b.eop || mode_i >= vf->nmodes) return -1;
    const Mode *mode = &vf->modes[mode_i];
    const Mapping *map = &vf->maps[mode->mapping];
    int bf = mode->blockflag;
    int n = vf->bs[bf], n2 = n / 2;
    int prevw = 0, nextw = 0;
    if (bf) { prevw = (int)br_read(&b, 1); nextw = (int)br_read(&b, 1); }
    if (b.eop) return -1;
    int ch = vf->channels;

    /* floors */
    for (int c = 0; c < ch; c++) {
        int sub = map->mux[c];
        const Floor1 *f = &vf->floors[map->sub_floor[sub]];
        vf->floor_used[c] = (uint8_t)floor1_decode(vf, &b, f, vf->floor_y + c * 65);
        vf->no_residue[c] = (uint8_t)!vf->floor_used[c];
        if (b.eop) { /* end of packet during floor: channel and all remaining are zero */
            vf->floor_used[c] = 0; vf->no_residue[c] = 1;
        }
    }
    for (int s = 0; s < map->coupling_steps; s++) {
        int m = map->mag[s], a = map->ang[s];
        if (!vf->no_residue[m] || !vf->no_residue[a]) vf->no_residue[m] = vf->no_residue[a] = 0;
    }
    /* residues */
    for (int c = 0; c < ch; c++) memset(vf->spec[c], 0, (size_t)n2 * sizeof(float));
    for (int s = 0; s < map->submaps; s++) {
        float *vecs[256];
        uint8_t dnd[256];
        int cnt = 0;
        for (int c = 0; c < ch; c++) {
            if (map->mux[c] != s) continue;
            vecs[cnt] = vf->spec[c];
            dnd[cnt] = vf->no_residue[c];
            cnt++;
        }
        if (cnt) residue_decode(vf, &b, &vf->residues[map->sub_residue[s]], vecs, cnt, dnd, n2);
    }
    vf->dbg_packets++;
    if (b.eop) vf->dbg_eop++; else if ((uint64_t)pl * 8 - b.consumed >= 8) vf->dbg_leftover++;
    /* inverse coupling */
    for (int s = map->coupling_steps - 1; s >= 0; s--) {
        float *M = vf->spec[map->mag[s]], *A = vf->spec[map->ang[s]];
        for (int i = 0; i < n2; i++) {
            float m = M[i], a = A[i], nm, na;
            if (m > 0) {
                if (a > 0) { nm = m; na = m - a; } else { na = m; nm = m + a; }
            } else {
                if (a > 0) { nm = m; na = m + a; } else { na = m; nm = m - a; }
            }
            M[i] = nm; A[i] = na;
        }
    }
    /* floor * residue, imdct, window */
    int ls, ln, rs, rn;
    if (bf && !prevw) { ls = n / 4 - vf->bs[0] / 4; ln = vf->bs[0] / 2; } else { ls = 0; ln = n2; }
    if (bf && !nextw) { rs = n * 3 / 4 - vf->bs[0] / 4; rn = vf->bs[0] / 2; } else { rs = n2; rn = n2; }
    const float *lslope = vf->slope[ln == vf->bs[0] / 2 ? 0 : 1];
    const float *rslope = vf->slope[rn == vf->bs[0] / 2 ? 0 : 1];
    for (int c = 0; c < ch; c++) {
        float *p = vf->pcm[c];
        if (!vf->floor_used[c]) {
            memset(p, 0, (size_t)n * sizeof(float));
            continue;
        }
        const Floor1 *f = &vf->floors[map->sub_floor[map->mux[c]]];
        floor1_apply(vf, f, vf->floor_y + c * 65, vf->spec[c], n2);
        imdct(&vf->imdct[bf], vf->spec[c], p);
        for (int i = 0; i < ls; i++) p[i] = 0;
        for (int i = 0; i < ln; i++) p[ls + i] *= lslope[i];
        for (int i = 0; i < rn; i++) p[rs + i] *= rslope[rn - 1 - i];
        for (int i = rs + rn; i < n; i++) p[i] = 0;
    }
    /* overlap-add */
    int count = 0;
    if (vf->prev_n) {
        int pn = vf->prev_n;
        count = pn / 4 + n / 4;
        int shift = n / 4 - pn / 4;      /* cur index = j + shift */
        for (int c = 0; c < ch; c++) {
            float *o = vf->out[c], *pv = vf->prev[c], *p = vf->pcm[c];
            for (int j = 0; j < count; j++) {
                float s = j < pn / 2 ? pv[j] : 0.0f;
                int ci = j + shift;
                if (ci >= 0 && ci < n) s += p[ci];
                o[j] = s;
            }
        }
    }
    for (int c = 0; c < ch; c++) memcpy(vf->prev[c], vf->pcm[c] + n2, (size_t)n2 * sizeof(float));
    vf->prev_n = n;
    return count;
}

static int decode_next(VorbisFile *vf) {
    while (!vf->finished) {
        const uint8_t *pk; size_t pl; int64_t gr; int fin;
        if (!ogg_next_packet(vf, &pk, &pl, &gr, &fin)) { vf->finished = 1; return 0; }
        if (pl == 0) continue;
        int cnt = decode_packet(vf, pk, pl);
        if (cnt < 0) continue;
        vf->samples_out += cnt;
        if (fin && gr >= 0) {
            if (vf->samples_out > gr) {
                int64_t over = vf->samples_out - gr;
                cnt = over >= cnt ? 0 : cnt - (int)over;
                vf->samples_out = gr;
            }
            vf->finished = 1;
        }
        vf->out_pos = 0;
        vf->out_len = cnt;
        if (cnt > 0) return 1;
    }
    return 0;
}

int vorbis_read_float(VorbisFile *vf, float *out, int max_frames) {
    if (!vf || max_frames <= 0) return 0;
    int got = 0, ch = vf->channels;
    while (got < max_frames) {
        if (vf->out_pos >= vf->out_len && !decode_next(vf)) break;
        int n = vf->out_len - vf->out_pos;
        if (n > max_frames - got) n = max_frames - got;
        for (int c = 0; c < ch; c++) {
            const float *src = vf->out[c] + vf->out_pos;
            for (int i = 0; i < n; i++) out[(got + i) * ch + c] = src[i];
        }
        vf->out_pos += n;
        got += n;
    }
    return got;
}

int vorbis_read_s16(VorbisFile *vf, int16_t *out, int max_frames) {
    if (!vf || max_frames <= 0) return 0;
    int got = 0, ch = vf->channels;
    while (got < max_frames) {
        if (vf->out_pos >= vf->out_len && !decode_next(vf)) break;
        int n = vf->out_len - vf->out_pos;
        if (n > max_frames - got) n = max_frames - got;
        for (int c = 0; c < ch; c++) {
            const float *src = vf->out[c] + vf->out_pos;
            for (int i = 0; i < n; i++) {
                float s = src[i] * 32767.0f;
                if (!(s == s)) s = 0;
                if (s > 32767.0f) s = 32767.0f; else if (s < -32768.0f) s = -32768.0f;
                int v = s >= 0 ? (int)(s + 0.5f) : (int)(s - 0.5f);
                out[(got + i) * ch + c] = (int16_t)(v > 32767 ? 32767 : v);
            }
        }
        vf->out_pos += n;
        got += n;
    }
    return got;
}

static void *decode_all(const uint8_t *data, size_t len, int *channels, int *rate, int64_t *frames, int as_float) {
    VorbisFile *vf = vorbis_open(data, len, 0, NULL);
    if (!vf) return NULL;
    int ch = vf->channels;
    size_t ssz = as_float ? sizeof(float) : sizeof(int16_t);
    int64_t cap = vf->last_granule > 0 && vf->last_granule < (1ll << 31) ? vf->last_granule + 4096 : 65536;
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
    if (rate) *rate = vf->rate;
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

/* test hook: packets decoded, packets that ran past their end, packets with >= 1 unused byte */
void vorbis_debug_stats(const VorbisFile *vf, int64_t *packets, int64_t *eop, int64_t *leftover);
void vorbis_debug_stats(const VorbisFile *vf, int64_t *packets, int64_t *eop, int64_t *leftover) {
    *packets = vf->dbg_packets; *eop = vf->dbg_eop; *leftover = vf->dbg_leftover;
}
