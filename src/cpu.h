/* cpu.h - run-time CPU feature detection for the SIMD paths, on the three architectures the client is built for.
 *
 * x86_64: the build assumes plain x86_64 (SSE2 is part of the architecture, nothing newer), so a binary runs on any
 * x86_64 CPU. Code that has a faster path for a newer instruction set compiles that path with a function-level
 * target attribute (CPU_TARGET below) and picks it at run time from cpu_features().
 *
 * arm64 (aarch64): Advanced SIMD ("NEON") is part of the architecture, as SSE2 is of x86_64, so the NEON paths need
 * no attribute and no question; the optional extensions (CRC32, AES/PMULL, the dot product, SVE) are asked of the
 * operating system - getauxval / elf_aux_info, OpenBSD's machdep sysctl, IsProcessorFeaturePresent on Windows - and
 * reported. None of the kernels needs one of them.
 *
 * riscv64: the V extension (RVV 1.0) is optional, and most riscv64 systems are built for rv64gc without it. With a
 * compiler that can compile one function for V while the rest of the file is not (target("arch=+v"): clang 19 and
 * gcc 15 on), the RVV paths are built with that attribute (CPU_RVV_TARGET) and picked at run time when the kernel
 * says V is there and enabled for the process (riscv_hwprobe and prctl on Linux, elf_aux_info on FreeBSD). Where
 * there is no such question to ask (OpenBSD, NetBSD) or the compiler cannot do it, the RVV paths are there only in a
 * build compiled for V as a whole (-march=rv64gcv, which defines __riscv_vector), and are then always used.
 * Zba/Zbb/Zbs are reported.
 *
 * Every SIMD path in the tree is required to produce exactly what its portable path produces - the same doubles, the
 * same bytes - and each has a test that compares the two (tests/test_simd.c for the kernels of src/simd.c).
 *
 * SC_SIMD in the environment caps what is used, for testing and measuring: "none" (portable C everywhere), "sse2",
 * "sse41", "avx", "avx2" on x86_64, "neon" on arm64, "rvv" on riscv64. Anything else, or unset, means everything the
 * CPU and the OS support. */
#ifndef SC_CPU_H
#define SC_CPU_H

enum {
    /* x86_64 */
    CPU_SSE2   = 1 << 0,
    CPU_SSSE3  = 1 << 1,
    CPU_SSE41  = 1 << 2,
    CPU_SSE42  = 1 << 3,
    CPU_POPCNT = 1 << 4,
    CPU_PCLMUL = 1 << 5,
    CPU_AVX    = 1 << 6,    /* CPUID says so and the OS saves the YMM state (XGETBV) */
    CPU_AVX2   = 1 << 7,
    CPU_FMA    = 1 << 8,    /* detected and reported, never used: an FMA rounds once where Java rounds twice */
    CPU_BMI2   = 1 << 9,
    /* arm64 */
    CPU_NEON   = 1 << 12,   /* Advanced SIMD: always there on arm64 */
    CPU_A64CRC = 1 << 13,   /* CRC32 instructions; reported */
    CPU_A64AES = 1 << 14,   /* AES + PMULL; reported */
    CPU_A64DOT = 1 << 15,   /* SDOT/UDOT; reported */
    CPU_A64SVE = 1 << 16,   /* SVE; reported */
    /* riscv64 */
    CPU_RVV    = 1 << 20,   /* V 1.0, present and enabled for this process */
    CPU_ZBA    = 1 << 21,   /* reported */
    CPU_ZBB    = 1 << 22,   /* reported */
    CPU_ZBS    = 1 << 23    /* reported */
};

/* The first vector level of each architecture: what a test means by "the baseline SIMD paths" on any of the three */
#define CPU_SIMD_BASE (CPU_SSE2 | CPU_NEON | CPU_RVV)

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
/* "x86_64", "aarch64", "riscv64" or "unknown": what this binary was compiled for */
const char *cpu_arch(void);
/* The processor's name ("" when the system does not say): CPUID's brand string on x86_64, the registry's on Windows,
 * hw.model on the BSDs, /proc/cpuinfo on Linux. First asked by cpu_log, at start-up. */
const char *cpu_name(void);

/* SC_SIMD_EMUL_NEON / SC_SIMD_EMUL_RVV: tests only (tests/simd_emul/). src/simd.c, src/gl_soft.c and this file's
 * cpu.c are compiled on the x86_64 build machine with the NEON or the RVV paths in, against portable C models of the
 * intrinsics those paths use, so that code with no hardware here can at least have its logic run and compared.
 * Nothing that ships is ever built that way. */
#if defined(SC_SIMD_EMUL_NEON) || defined(SC_SIMD_EMUL_RVV)
#define SC_SIMD_EMUL 1
#else
#define SC_SIMD_EMUL 0
#endif

/* x86 with a compiler that has function-level target attributes and the intrinsics headers: the SIMD paths exist. */
#if (defined(__x86_64__) || defined(_M_X64)) && (defined(__GNUC__) || defined(__clang__)) && !SC_SIMD_EMUL
#define SC_X86_SIMD 1
#define CPU_TARGET(t) __attribute__((target(t)))
#else
#define SC_X86_SIMD 0
#define CPU_TARGET(t)
#endif

/* arm64: <arm_neon.h> and the NEON paths, always */
#if ((defined(__aarch64__) || defined(_M_ARM64)) && !SC_SIMD_EMUL) || defined(SC_SIMD_EMUL_NEON)
#define SC_NEON 1
#else
#define SC_NEON 0
#endif

/* riscv64: SC_RVV when the RVV paths are compiled in; SC_RVV_ALWAYS when the whole build targets V (no run-time
 * question, and no attribute); CPU_RVV_TARGET on each function that uses the vector intrinsics otherwise.
 * -DSC_NO_RVV leaves them out (the Makefile adds it when its probe finds the compiler cannot build them). */
#if defined(SC_SIMD_EMUL_RVV)
#define SC_RVV 1
#define SC_RVV_ALWAYS 1
#define CPU_RVV_TARGET
#elif defined(__riscv) && defined(__riscv_xlen) && !defined(SC_NO_RVV) && !SC_SIMD_EMUL
#if __riscv_xlen == 64 && defined(__riscv_vector)
#define SC_RVV 1
#define SC_RVV_ALWAYS 1
#define CPU_RVV_TARGET
#elif __riscv_xlen == 64 && ((defined(__clang__) && __clang_major__ >= 19) || \
                             (!defined(__clang__) && defined(__GNUC__) && __GNUC__ >= 15))
#define SC_RVV 1
#define SC_RVV_ALWAYS 0
#define CPU_RVV_TARGET __attribute__((target("arch=+v")))
#endif
#endif
#ifndef SC_RVV
#define SC_RVV 0
#define SC_RVV_ALWAYS 0
#define CPU_RVV_TARGET
#endif

/* Some vector path is compiled into this build */
#define SC_ANY_SIMD (SC_X86_SIMD || SC_NEON || SC_RVV)

#endif
