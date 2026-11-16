/* cpu.c - run-time CPU feature detection (cpu.h).
 *
 * CPUID leaf 1 and leaf 7 give the instruction sets; AVX additionally needs the OS to save the YMM registers on a
 * context switch, which CPUID.1:ECX.OSXSAVE plus XGETBV(0) bits 1 and 2 report - a CPU that has AVX under an OS
 * that does not enable it must take the SSE paths. */
#include "cpu.h"
#include "util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if SC_X86_SIMD
#include <cpuid.h>

static unsigned xgetbv0(void) {
    unsigned eax, edx;
    __asm__ volatile(".byte 0x0f, 0x01, 0xd0" : "=a"(eax), "=d"(edx) : "c"(0));   /* xgetbv, spelled for old assemblers */
    return eax;
}

static unsigned detect(char *brand, int brand_n) {
    unsigned a, b, c, d, f = CPU_SSE2;   /* SSE2 is part of x86_64 */
    if (brand && brand_n > 0) {
        brand[0] = 0;
        if (__get_cpuid(0x80000000u, &a, &b, &c, &d) && a >= 0x80000004u) {
            unsigned r[12];
            for (unsigned i = 0; i < 3; i++) __get_cpuid(0x80000002u + i, &r[i * 4], &r[i * 4 + 1], &r[i * 4 + 2], &r[i * 4 + 3]);
            char s[49];
            memcpy(s, r, 48);
            s[48] = 0;
            const char *p = s;
            while (*p == ' ') p++;
            snprintf(brand, (size_t)brand_n, "%s", p);
        }
    }
    if (!__get_cpuid(1, &a, &b, &c, &d)) return f;
    if (c & (1u << 9))  f |= CPU_SSSE3;
    if (c & (1u << 19)) f |= CPU_SSE41;
    if (c & (1u << 20)) f |= CPU_SSE42;
    if (c & (1u << 23)) f |= CPU_POPCNT;
    if (c & (1u << 1))  f |= CPU_PCLMUL;
    int os_avx = (c & (1u << 27)) && (xgetbv0() & 6) == 6;   /* OSXSAVE, and XMM + YMM state enabled */
    if (os_avx && (c & (1u << 28))) f |= CPU_AVX;
    if (os_avx && (c & (1u << 12))) f |= CPU_FMA;
    unsigned max_leaf = 0, t1, t2, t3;
    __get_cpuid(0, &max_leaf, &t1, &t2, &t3);
    if (max_leaf >= 7) {
        __cpuid_count(7, 0, a, b, c, d);
        if (os_avx && (f & CPU_AVX) && (b & (1u << 5))) f |= CPU_AVX2;
        if (b & (1u << 8)) f |= CPU_BMI2;
    }
    return f;
}
#else
static unsigned detect(char *brand, int brand_n) {
    if (brand && brand_n > 0) brand[0] = 0;
    return 0;
}
#endif

/* The cap from SC_SIMD: the features each level keeps. */
static unsigned cap_mask(void) {
    const char *e = getenv("SC_SIMD");
    if (!e || !*e) return ~0u;
    if (!strcmp(e, "none") || !strcmp(e, "0") || !strcmp(e, "c")) return 0;
    unsigned sse2 = CPU_SSE2, sse41 = sse2 | CPU_SSSE3 | CPU_SSE41 | CPU_SSE42 | CPU_POPCNT | CPU_PCLMUL;
    if (!strcmp(e, "sse2")) return sse2;
    if (!strcmp(e, "sse41") || !strcmp(e, "sse4.1") || !strcmp(e, "sse42")) return sse41;
    if (!strcmp(e, "avx")) return sse41 | CPU_AVX;
    if (!strcmp(e, "avx2")) return sse41 | CPU_AVX | CPU_AVX2 | CPU_FMA | CPU_BMI2;
    return ~0u;
}

static volatile int cached_ready;
static volatile unsigned cached;

unsigned cpu_features(void) {
    /* Idempotent: two threads racing the first call compute the same value and store it, so no lock is needed. */
    if (!cached_ready) {
        cached = detect(NULL, 0) & cap_mask();
        cached_ready = 1;
    }
    return cached;
}

void cpu_force_mask(unsigned mask) {
    cached = detect(NULL, 0) & mask;
    cached_ready = 1;
}

static void feature_names(unsigned f, char *out, int n) {
    static const struct { unsigned bit; const char *name; } N[] = {
        {CPU_SSE2, "SSE2"}, {CPU_SSSE3, "SSSE3"}, {CPU_SSE41, "SSE4.1"}, {CPU_SSE42, "SSE4.2"}, {CPU_POPCNT, "POPCNT"},
        {CPU_PCLMUL, "PCLMUL"}, {CPU_AVX, "AVX"}, {CPU_AVX2, "AVX2"}, {CPU_FMA, "FMA"}, {CPU_BMI2, "BMI2"},
    };
    int at = 0;
    if (n <= 0) return;
    out[0] = 0;
    /* snprintf returns the length it wanted, not what it wrote: clamp to what fits, so that out + at never points
     * past the end of out (a truncated list is still NUL-terminated by the call that filled it). */
    for (size_t i = 0; i < sizeof N / sizeof N[0] && at < n - 1; i++)
        if (f & N[i].bit) {
            int w = snprintf(out + at, (size_t)(n - at), "%s%s", at ? " " : "", N[i].name);
            if (w < 0) break;
            at = w < n - 1 - at ? at + w : n - 1;
        }
    if (!at) snprintf(out, (size_t)n, "none");
}

/* The widest path the SIMD code takes with these features. */
static const char *level_name(unsigned f) {
    if (f & CPU_AVX2) return "avx2";
    if (f & CPU_AVX) return "avx";
    if (f & CPU_SSE41) return "sse4.1";
    if (f & CPU_SSE2) return "sse2";
    return "portable C";
}

void cpu_describe(char *out, int n) {
    char names[160];
    feature_names(detect(NULL, 0), names, sizeof names);
    snprintf(out, (size_t)n, "%s; SIMD paths: %s", names, level_name(cpu_features()));
}

void cpu_log(void) {
    char brand[64], desc[240];
    detect(brand, sizeof brand);
    cpu_describe(desc, sizeof desc);
    log_info("cpu: %s%s%s", brand[0] ? brand : "", brand[0] ? ": " : "", desc);
}
