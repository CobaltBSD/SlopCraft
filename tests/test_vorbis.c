/* test_vorbis.c - Ogg Vorbis decoder tests against real Minecraft sound assets.
 * usage: test_vorbis [root] [--all]   (root = game directory containing assets/, default ".")
 * Build (Git Bash, project root):
 *   clang -std=c99 -Wall -Wextra -Wno-unused-parameter -O2 -Isrc -o build/test_vorbis.exe tests/test_vorbis.c \
 *     src/vorbis.c src/assets.c src/util.c src/zip.c src/compress.c src/json.c src/png.c src/nbt.c */
#include "../src/vorbis.h"
#include "../src/assets.h"
#include "../src/util.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

double vorbis_imdct_selftest(int n);
void vorbis_debug_stats(const VorbisFile *vf, int64_t *packets, int64_t *eop, int64_t *leftover);

static int write_wav(const char *path, const int16_t *pcm, int64_t frames, int ch, int rate) {
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    uint32_t data_len = (uint32_t)(frames * ch * 2);
    uint8_t h[44];
    memcpy(h, "RIFF", 4);
    uint32_t v = 36 + data_len; memcpy(h + 4, &v, 4);
    memcpy(h + 8, "WAVEfmt ", 8);
    v = 16; memcpy(h + 16, &v, 4);
    uint16_t s = 1; memcpy(h + 20, &s, 2);
    s = (uint16_t)ch; memcpy(h + 22, &s, 2);
    v = (uint32_t)rate; memcpy(h + 24, &v, 4);
    v = (uint32_t)(rate * ch * 2); memcpy(h + 28, &v, 4);
    s = (uint16_t)(ch * 2); memcpy(h + 32, &s, 2);
    s = 16; memcpy(h + 34, &s, 2);
    memcpy(h + 36, "data", 4);
    memcpy(h + 40, &data_len, 4);
    fwrite(h, 1, 44, f);
    fwrite(pcm, 2, (size_t)frames * (size_t)ch, f);
    fclose(f);
    return 1;
}

typedef struct { int ok; int ch, rate; int64_t frames; double rms, secs; } DecodeResult;

static DecodeResult check_float_decode(const char *name, const uint8_t *d, size_t n, int verbose) {
    DecodeResult r = {0, 0, 0, 0, 0, 0};
    clock_t t0 = clock();
    float *pcm = vorbis_decode_float(d, n, &r.ch, &r.rate, &r.frames);
    r.secs = (double)(clock() - t0) / CLOCKS_PER_SEC;
    if (!pcm) { fprintf(stderr, "decode failed: %s\n", name); return r; }
    double sum = 0;
    int64_t nan = 0, samples = r.frames * r.ch;
    float peak = 0;
    for (int64_t i = 0; i < samples; i++) {
        float x = pcm[i];
        if (!(x == x) || x > 1e6f || x < -1e6f) { nan++; continue; }
        sum += (double)x * x;
        if (fabsf(x) > peak) peak = fabsf(x);
    }
    r.rms = samples ? sqrt(sum / (double)samples) : 0;
    /* granule-derived length must match what we produced */
    VorbisFile *vf = vorbis_open(d, n, 0, NULL);
    int64_t tf = vorbis_total_frames(vf), pk = 0, eop = 0, left = 0;
    if (vf) {
        static float tmp[8192 * 2];
        while (vorbis_read_float(vf, tmp, 8192) > 0) {}
        vorbis_debug_stats(vf, &pk, &eop, &left);
    }
    vorbis_close(vf);
    /* a desynchronised bitstream shows up as packets overrunning their end or leaving whole bytes unread */
    if (eop || left > pk / 50) { fprintf(stderr, "%s: %lld packets, %lld overran, %lld left bytes unread\n", name, (long long)pk, (long long)eop, (long long)left); nan++; }
    if (verbose)
        printf("%-40s ch=%d rate=%d frames=%lld (granule %lld) %.2fs rms=%.4f peak=%.3f nan=%lld decode %.3fs\n",
               name, r.ch, r.rate, (long long)r.frames, (long long)tf, r.rate ? (double)r.frames / r.rate : 0.0,
               r.rms, peak, (long long)nan, r.secs);
    r.ok = (r.ch == 1 || r.ch == 2) && (r.rate >= 8000 && r.rate <= 192000) &&
           r.frames > 0 && nan == 0 && r.rms > 1e-4 && peak < 4.0f && (tf < 0 || tf == r.frames);
    if (!r.ok) fprintf(stderr, "bad decode: %s (ch=%d rate=%d frames=%lld granule=%lld rms=%g nan=%lld)\n", name, r.ch, r.rate,
                       (long long)r.frames, (long long)tf, r.rms, (long long)nan);
    free(pcm);
    return r;
}

int main(int argc, char **argv) {
    const char *root = ".";
    int all = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--all")) all = 1;
        else root = argv[i];
    }

    /* 1. IMDCT against its definition for every legal block size */
    for (int n = 64; n <= 8192; n *= 2) {
        double e = vorbis_imdct_selftest(n);
        printf("imdct n=%d max err %.3g\n", n, e);
        CHECK(e < 1e-3 * (n / 64));
    }

    /* 2. garbage input */
    {
        uint8_t junk[256];
        for (int i = 0; i < 256; i++) junk[i] = (uint8_t)(i * 37 + 11);
        int err = 0;
        CHECK(vorbis_open(junk, sizeof junk, 0, &err) == NULL && err == VORBIS_ERR_NOT_OGG);
        CHECK(vorbis_open(NULL, 0, 0, &err) == NULL);
    }

    assets_init(root);

    /* 3. specific sounds */
    static const char *names[] = {"sounds/dig/stone1.ogg", "sounds/random/click.ogg", "sounds/mob/zombie/say1.ogg",
                                  "sounds/ambient/cave/cave1.ogg", "sounds/music/game/calm1.ogg"};
    for (size_t i = 0; i < sizeof names / sizeof *names; i++) {
        size_t n;
        uint8_t *d = assets_load("minecraft", names[i], &n);
        CHECK(d != NULL);
        if (!d) { fprintf(stderr, "missing asset %s\n", names[i]); continue; }
        DecodeResult r = check_float_decode(names[i], d, n, 1);
        CHECK(r.ok);
        if (i == 0) {
            CHECK(r.frames > 1000 && r.frames < 44100 * 3);
            int ch, rate; int64_t fr;
            int16_t *s16 = vorbis_decode_s16(d, n, &ch, &rate, &fr);
            CHECK(s16 && fr == r.frames);
            CHECK(s16 && write_wav("build/test_vorbis_stone1.wav", s16, fr, ch, rate));
            free(s16);
        }
        if (i == 4) {
            CHECK(r.frames > 44100 * 60);          /* calm1 is several minutes long */
            printf("calm1 decode speed: %.1fx realtime\n", r.secs > 0 ? (double)r.frames / r.rate / r.secs : 0.0);
            /* incremental streaming read must equal the one-shot decode length; test rewind */
            VorbisFile *vf = vorbis_open(d, n, 0, NULL);
            CHECK(vf != NULL);
            if (vf) {
                int16_t buf[4096 * 2];
                int64_t tot = 0; int got;
                while ((got = vorbis_read_s16(vf, buf, 1000 + (int)(tot % 3000))) > 0) tot += got;
                CHECK(tot == r.frames);
                vorbis_rewind(vf);
                got = vorbis_read_s16(vf, buf, 4096);
                CHECK(got == 4096);
                int16_t *ref = vorbis_decode_s16(d, n, NULL, NULL, NULL);
                CHECK(ref && memcmp(ref, buf, 4096 * 2 * (size_t)vorbis_channels(vf)) == 0);
                free(ref);
                vorbis_close(vf);
            }
        }
        /* 4. truncation / corruption robustness (not on the multi-MB music file for speed) */
        if (i < 2) {
            int opened = 0;
            size_t stepsz = n / 150 + 1;
            for (size_t cut = 0; cut < n; cut += stepsz) {
                int ch, rate; int64_t fr;
                int16_t *p = vorbis_decode_s16(d, cut, &ch, &rate, &fr);
                if (p) { opened++; CHECK(fr >= 0 && fr <= r.frames); }
                free(p);
            }
            printf("truncated %s: %d/%d prefixes decodable, no crash\n", names[i], opened, (int)(n / stepsz + 1));
            uint8_t *cp = malloc(n);
            uint32_t seed = 99;
            for (int iter = 0; iter < 300; iter++) {
                memcpy(cp, d, n);
                for (int k = 0; k < 1 + iter % 8; k++) {
                    seed = seed * 1664525u + 1013904223u;
                    size_t pos = (seed >> 4) % n;
                    seed = seed * 1664525u + 1013904223u;
                    cp[pos] ^= (uint8_t)(1 + (seed >> 24) % 255);
                }
                float *p = vorbis_decode_float(cp, n, NULL, NULL, NULL);
                free(p);
            }
            free(cp);
            printf("corrupted %s: 300 bit-flipped variants, no crash\n", names[i]);
        }
        free(d);
    }

    /* 5. optionally every non-music sound in the asset index */
    if (all) {
        char path[1024];
        snprintf(path, sizeof path, "%s/assets/indexes/1.12.json", root);
        size_t n;
        uint8_t *txt = file_read(path, &n);
        JVal *j = txt ? json_parse((const char *)txt) : NULL;
        JVal *objs = json_get(j, "objects");
        int total = 0, ok = 0;
        clock_t t0 = clock();
        for (int i = 0; objs && i < objs->count; i++) {
            const char *k = objs->keys[i];
            size_t kl = strlen(k);
            if (strncmp(k, "minecraft/sounds/", 17) != 0 || kl < 4 || strcmp(k + kl - 4, ".ogg") != 0) continue;
            if (strstr(k, "/music/") || strstr(k, "/records/")) continue;
            size_t dl;
            uint8_t *d = assets_load("minecraft", k + 10, &dl);
            if (!d) continue;
            total++;
            DecodeResult r = check_float_decode(k, d, dl, 0);
            /* a handful of vanilla sounds are legitimately (near) silent; only structure must be valid */
            if (r.ch > 0 && r.frames > 0) ok++;
            else fprintf(stderr, "failed: %s\n", k);
            free(d);
        }
        printf("decoded %d/%d sound files in %.1fs\n", ok, total, (double)(clock() - t0) / CLOCKS_PER_SEC);
        CHECK(total > 500 && ok == total);
        json_free(j);
        free(txt);
    }

    assets_shutdown();
    if (fails) { printf("test_vorbis: %d FAILURES\n", fails); return 1; }
    printf("test_vorbis: all passed\n");
    return 0;
}
