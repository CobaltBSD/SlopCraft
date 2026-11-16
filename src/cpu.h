/* cpu.h - run-time CPU feature detection for the SIMD paths.
 *
 * SlopCraft is built for plain x86_64 (SSE2 is part of the architecture, nothing newer is assumed), so a binary
 * runs on any x86_64 CPU. Code that has a faster path for a newer instruction set compiles that path with a
 * function-level target attribute (CPU_TARGET below) and picks it at run time from cpu_features(); the portable C
 * path stays for every other architecture and for CPUs without the extension. Every SIMD path in the tree is
 * required to produce exactly what its portable path produces - the same doubles, the same bytes - and each has a
 * test that compares the two.
 *
 * SC_SIMD in the environment caps what is used, for testing and measuring: "none" (portable C everywhere), "sse2",
 * "sse41", "avx", "avx2". Anything else, or unset, means everything the CPU and the OS support. */
#ifndef SC_CPU_H
#define SC_CPU_H

enum {
    CPU_SSE2   = 1 << 0,
    CPU_SSSE3  = 1 << 1,
    CPU_SSE41  = 1 << 2,
    CPU_SSE42  = 1 << 3,
    CPU_POPCNT = 1 << 4,
    CPU_PCLMUL = 1 << 5,
    CPU_AVX    = 1 << 6,    /* CPUID says so and the OS saves the YMM state (XGETBV) */
    CPU_AVX2   = 1 << 7,
    CPU_FMA    = 1 << 8,    /* detected and reported, never used: an FMA rounds once where Java rounds twice */
    CPU_BMI2   = 1 << 9
};

/* The feature set, after the SC_SIMD cap. Cheap after the first call; the first call is made from the main thread
 * at start-up (cpu_log) so that worker threads only ever read the cached value. */
unsigned cpu_features(void);
/* Tests only: the feature set becomes what the CPU has, masked by `mask` (in place of SC_SIMD's cap), so that one
 * process can run every path and compare each with the portable one. Never called while other threads are in
 * SIMD code. */
void cpu_force_mask(unsigned mask);
/* Writes "SSE2 SSSE3 SSE4.1 ..." (what the CPU has, before the cap) and the path cap into out. */
void cpu_describe(char *out, int n);
/* Logs the CPU's name, its features and the SIMD level in use. */
void cpu_log(void);

/* x86 with a compiler that has function-level target attributes and the intrinsics headers: the SIMD paths exist.
 * Elsewhere every caller uses its portable path. */
#if (defined(__x86_64__) || defined(_M_X64)) && (defined(__GNUC__) || defined(__clang__))
#define SC_X86_SIMD 1
#define CPU_TARGET(t) __attribute__((target(t)))
#else
#define SC_X86_SIMD 0
#define CPU_TARGET(t)
#endif

#endif
