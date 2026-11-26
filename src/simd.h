/* simd.h - the vector kernels: the small loops over plain arrays that the hot paths of worldgen, the chunk codecs,
 * the sky light and the mixer spend their time in, each written once in portable C and once per instruction set:
 * SSE2 / SSSE3 / AVX on x86_64, NEON on arm64, RVV (the V extension) on riscv64. Each call takes the best version
 * cpu_features() allows (cpu.h), so SC_SIMD and cpu_force_mask steer them like every other SIMD path.
 *
 * Every version of a kernel produces exactly what its portable C produces - the same bytes, the same doubles
 * (floating-point versions do the same IEEE operations in the same order, never a fused multiply-add) - for every
 * input its contract allows. tests/test_simd.c runs every version this build and this CPU have against the C on
 * random inputs, and runs the NEON and RVV versions on the x86_64 build machine too, compiled against portable
 * models of their intrinsics (tests/simd_emul). The contracts below are the kernels' only assumptions: sizes are
 * fixed or multiples as stated, and nothing needs to be aligned beyond its type (unaligned vector loads are used
 * throughout, and the RVV versions never load or store a wider element than the array's own type).
 *
 * All three architectures are little-endian, which the byte orders below rely on (a uint64_t's byte k holds its bits
 * 8k..8k+7). */
#ifndef SC_SIMD_H
#define SC_SIMD_H

#include <stddef.h>
#include <stdint.h>

/* gen_noise.c: the tail of NoiseGeneratorImproved.populateNoiseArray's y loop, for k in [0, n):
 *   m1 = lerp(fy[k], l1[k], l2[k]); m2 = lerp(fy[k], l3[k], l4[k]); arr[k] = arr[k] + lerp(fz, m1, m2) * inv
 * with lerp(t, a, b) = a + t * (b - a), each operation rounded on its own as Java does. A function to call, picked
 * once per populate call, because it is called for every column of every octave. */
typedef void (*SimdNoiseTail)(double *arr, const double *l1, const double *l2, const double *l3, const double *l4,
                              const double *fy, double fz, double inv, int n);
SimdNoiseTail simd_noise_tail(void);

/* Where an array of 16-bit values changes: bit i of bits (bits[i / 64] >> (i % 64)) is set when i == 0 or
 * v[i] != v[i - 1]. n is a multiple of 64. The run finder behind the section loops of region.c and world.c. */
void simd_changes16(const uint16_t *v, int n, uint64_t *bits);

/* net_protocol.c, BlockStateContainer.read for 4-bit sections: entry k*16+j is lut[(words[k] >> 4j) & 15], for
 * the 256 words of a section (native order) and its 4096 entries. */
void simd_read_states4(const uint64_t *words, const uint16_t lut[16], uint16_t *blocks);

/* net_protocol.c, BlockStateContainer.write: the palette of a section's 4096 ids in order of first appearance and
 * every entry's index in it. Returns the palette's length, or -1 when a 257th id appears (idx is then
 * unspecified). pal has room for 256 + 8 entries and idx for 4096 + 8 (a version may write a few past the end). */
int simd_states_palette(const uint16_t *blocks, uint16_t *pal, uint8_t *idx);

/* net_protocol.c: 4096 indices (each under 16) to 256 words, entry k*16+j in bits 4j..4j+3 of word k */
void simd_pack_states4(const uint8_t *idx, uint64_t *data);

/* region.c, AnvilChunkLoader's section arrays: entry k is blocks[k] << 4 | data nibble k | add nibble k << 12
 * (data or add NULL: 0), for the 4096 entries of a section; nibble k is the low nibble of byte k/2 when k is even,
 * the high one when it is odd. */
void simd_section_join(const uint8_t *blocks, const uint8_t *add, const uint8_t *data, uint16_t *out);
/* The reverse: blocks[k] = (in[k] >> 4) & 255, data nibble k = in[k] & 15, add nibble k = in[k] >> 12, every byte
 * of all three written. Returns whether any add nibble is not 0. */
int simd_section_split(const uint16_t *in, uint8_t *blocks, uint8_t *data, uint8_t *add);

/* world.c, Chunk.generateSkylightMap for all 256 columns of a chunk at once, one layer y (from the top down) per
 * call; column i is z * 16 + x. op is the layer's light opacities (0..255). For each column:
 *   newly found: op != 0 and found == 0 (bit i of newly, all four words written); found |= (op != 0 ? 0xFF : 0)
 *   when `lighting`: if (op == 0 && light != 15) op = 1; light = max(light - op, 0); and when nib is not NULL, the
 *     column's nibble in nib (the layer's 128 bytes of sky light, nibble i as above) becomes light where light is
 *     above 0 and stays what it was elsewhere
 * Returns whether any column is still live: not found yet, or (lighting) with light above 0. */
int simd_sky_layer(const uint8_t *op, uint8_t *light, uint8_t *found, uint64_t newly[4], uint8_t *nib, int lighting);

/* sound.c, the mixer's output: out[i] = the int16 nearest acc[i] * 32767 (ties to even, as lrintf in the default
 * rounding mode), clamped to [-32768, 32767], NaN to 0. */
void simd_mix_s16(const float *acc, int16_t *out, int n);

/* world.c, the mesh build's section cache: rows of light nibbles to one byte each. Row r is the 8 bytes nib + 8r
 * (16 nibbles; nibble k is the low nibble of byte k / 2 when k is even, the high one when it is odd) and becomes the
 * 16 bytes out + r * stride, each under 16. rows >= 0; stride >= 16; only those bytes are written. */
void simd_nibble_rows(const uint8_t *nib, int rows, uint8_t *out, int stride);

/* Whether any vector version is in use (some version of the kernels beyond the portable C may be picked) */
int simd_active(void);

/* Tests: every version of every kernel this build has. fn is the function cast to a common type; the caller casts
 * it back to the kernel's own (SimdNoiseTail for SIMD_K_NOISE_TAIL, the prototypes above for the rest).
 * needs is the cpu_features() bits it requires (0 for the portable C, which is each kernel's first). */
enum {
    SIMD_K_NOISE_TAIL, SIMD_K_CHANGES16, SIMD_K_READ_STATES4, SIMD_K_STATES_PALETTE, SIMD_K_PACK_STATES4,
    SIMD_K_SECTION_JOIN, SIMD_K_SECTION_SPLIT, SIMD_K_SKY_LAYER, SIMD_K_MIX_S16, SIMD_K_NIBBLE_ROWS, SIMD_K_COUNT
};
typedef struct {
    const char *isa;
    unsigned needs;
    void (*fn)(void);
} SimdVariant;
/* the versions of kernel k (SIMD_K_*), the portable C first; returns how many */
int simd_variants(int k, const SimdVariant **out);
const char *simd_kernel_name(int k);

#endif
