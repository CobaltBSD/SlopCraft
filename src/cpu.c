/* cpu.c - run-time CPU feature detection (cpu.h).
 *
 * x86_64: CPUID leaf 1 and leaf 7 give the instruction sets; AVX additionally needs the OS to save the YMM registers
 * on a context switch, which CPUID.1:ECX.OSXSAVE plus XGETBV(0) bits 1 and 2 report - a CPU that has AVX under an OS
 * that does not enable it must take the SSE paths.
 *
 * arm64: user code cannot read the ID registers itself on every system, so the operating system is asked: the
 * AT_HWCAP auxiliary vector on Linux (getauxval) and FreeBSD (elf_aux_info) - the same HWCAP_* bits on both -, the
 * ID_AA64ISAR0/PFR0 registers through sysctl on OpenBSD, IsProcessorFeaturePresent on Windows. NetBSD is left at
 * the baseline. NEON itself is never asked about: the architecture has it.
 *
 * riscv64: the riscv_hwprobe system call on Linux (6.4 on; AT_HWCAP's 'V' bit before it), with prctl asked whether
 * the vector unit is enabled for this process (a system can have it off by default); elf_aux_info's 'V' bit on
 * FreeBSD. OpenBSD and NetBSD have nothing to ask, and a build for them has the RVV paths only when it was compiled
 * for V as a whole (cpu.h). */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE 1   /* syscall(2) */
#endif
#include "cpu.h"
#include "util.h"
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

#if SC_X86_SIMD
#include <cpuid.h>
#endif
#if !SC_SIMD_EMUL && (defined(__aarch64__) || defined(_M_ARM64)) && defined(_WIN32)
#include <windows.h>
#endif
#if !SC_SIMD_EMUL && (defined(__aarch64__) || defined(__riscv)) && (defined(__linux__) || defined(__FreeBSD__))
#include <sys/auxv.h>
#endif
#if defined(__OpenBSD__) || defined(__FreeBSD__) || defined(__NetBSD__)
#include <sys/types.h>
#include <sys/sysctl.h>   /* hw.model; machdep's ID registers on OpenBSD/arm64 */
#endif
#if !SC_SIMD_EMUL && defined(__aarch64__) && defined(__OpenBSD__)
#include <machine/cpu.h>
#endif
#if !SC_SIMD_EMUL && defined(__riscv) && defined(__linux__)
#include <unistd.h>
#include <sys/syscall.h>
#include <sys/prctl.h>
#endif

#if SC_X86_SIMD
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

#elif SC_SIMD_EMUL
/* the tests' emulated builds: the one level they emulate, and no name */
static unsigned detect(char *brand, int brand_n) {
    if (brand && brand_n > 0) snprintf(brand, (size_t)brand_n, "emulated");
#ifdef SC_SIMD_EMUL_NEON
    return CPU_NEON;
#else
    return CPU_RVV;
#endif
}

#elif defined(__aarch64__) || defined(_M_ARM64)
static unsigned detect(char *brand, int brand_n) {
    unsigned f = CPU_NEON;
    if (brand && brand_n > 0) brand[0] = 0;
#if defined(_WIN32)
    /* winnt.h's numbers; an older mingw lacks the newer ones */
    if (IsProcessorFeaturePresent(31)) f |= CPU_A64CRC;    /* PF_ARM_V8_CRC32_INSTRUCTIONS_AVAILABLE */
    if (IsProcessorFeaturePresent(30)) f |= CPU_A64AES;    /* PF_ARM_V8_CRYPTO_INSTRUCTIONS_AVAILABLE */
    if (IsProcessorFeaturePresent(43)) f |= CPU_A64DOT;    /* PF_ARM_V82_DP_INSTRUCTIONS_AVAILABLE */
    if (IsProcessorFeaturePresent(46)) f |= CPU_A64SVE;    /* PF_ARM_SVE_INSTRUCTIONS_AVAILABLE */
    if (brand && brand_n > 0) {
        char name[64];
        DWORD len = sizeof name;
        if (RegGetValueA(HKEY_LOCAL_MACHINE, "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", "ProcessorNameString",
                         RRF_RT_REG_SZ, NULL, name, &len) == ERROR_SUCCESS)
            snprintf(brand, (size_t)brand_n, "%s", name);
    }
#elif defined(__linux__) || defined(__FreeBSD__)
    /* HWCAP_* of <asm/hwcap.h>, which FreeBSD's <machine/elf.h> repeats with the same values */
    unsigned long hw = 0;
#if defined(__linux__)
    hw = getauxval(AT_HWCAP);
#else
    if (elf_aux_info(AT_HWCAP, &hw, sizeof hw) != 0) hw = 0;
#endif
    if (hw & (1ul << 7))  f |= CPU_A64CRC;    /* HWCAP_CRC32 */
    if (hw & (1ul << 4))  f |= CPU_A64AES;    /* HWCAP_PMULL (with HWCAP_AES) */
    if (hw & (1ul << 20)) f |= CPU_A64DOT;    /* HWCAP_ASIMDDP */
    if (hw & (1ul << 22)) f |= CPU_A64SVE;    /* HWCAP_SVE */
#elif defined(__OpenBSD__) && defined(CPU_ID_AA64ISAR0)
    /* the ID registers as the kernel read them (sysctl machdep.id_aa64isar0 / id_aa64pfr0) */
    int mib[2] = {CTL_MACHDEP, CPU_ID_AA64ISAR0};
    uint64_t isar0 = 0, pfr0 = 0;
    size_t len = sizeof isar0;
    if (sysctl(mib, 2, &isar0, &len, NULL, 0) != 0) isar0 = 0;
    if ((isar0 >> 16) & 15) f |= CPU_A64CRC;          /* CRC32 */
    if (((isar0 >> 4) & 15) >= 2) f |= CPU_A64AES;    /* AES: 2 = AES + PMULL */
    if ((isar0 >> 44) & 15) f |= CPU_A64DOT;          /* DP */
#ifdef CPU_ID_AA64PFR0
    mib[1] = CPU_ID_AA64PFR0;
    len = sizeof pfr0;
    if (sysctl(mib, 2, &pfr0, &len, NULL, 0) != 0) pfr0 = 0;
    if ((pfr0 >> 32) & 15) f |= CPU_A64SVE;           /* SVE */
#endif
    (void)pfr0;
#endif
    return f;
}

#elif defined(__riscv) && defined(__riscv_xlen) && __riscv_xlen == 64
#if defined(__linux__)
/* <asm/hwprobe.h>, spelled out: the C library's headers may be older than the kernel */
struct sc_hwprobe { int64_t key; uint64_t value; };
#define SC_HWPROBE_KEY_IMA_EXT_0 4
#define SC_HWPROBE_IMA_V   (1ull << 2)
#define SC_HWPROBE_EXT_ZBA (1ull << 3)
#define SC_HWPROBE_EXT_ZBB (1ull << 4)
#define SC_HWPROBE_EXT_ZBS (1ull << 5)
#define SC_NR_RISCV_HWPROBE 258
#define SC_PR_RISCV_V_GET_CONTROL 70
#endif

static unsigned detect(char *brand, int brand_n) {
    unsigned f = 0, v = 0;
    if (brand && brand_n > 0) brand[0] = 0;
#if defined(__linux__)
    struct sc_hwprobe p = {SC_HWPROBE_KEY_IMA_EXT_0, 0};
    if (syscall(SC_NR_RISCV_HWPROBE, &p, 1, 0, NULL, 0) == 0 && p.key == SC_HWPROBE_KEY_IMA_EXT_0) {
        v = (p.value & SC_HWPROBE_IMA_V) != 0;
        if (p.value & SC_HWPROBE_EXT_ZBA) f |= CPU_ZBA;
        if (p.value & SC_HWPROBE_EXT_ZBB) f |= CPU_ZBB;
        if (p.value & SC_HWPROBE_EXT_ZBS) f |= CPU_ZBS;
    } else {
        v = (getauxval(AT_HWCAP) & (1ul << ('V' - 'A'))) != 0;   /* the single-letter extensions, one bit each */
    }
    /* the current thread's vector state: 2 is on; a kernel without V support has no such prctl */
    if (v) {
        int ctl = prctl(SC_PR_RISCV_V_GET_CONTROL, 0, 0, 0, 0);
        if (ctl >= 0 && (ctl & 3) != 2) v = 0;
    }
#elif defined(__FreeBSD__)
    unsigned long hw = 0;
    if (elf_aux_info(AT_HWCAP, &hw, sizeof hw) == 0) v = (hw & (1ul << ('v' - 'a'))) != 0;
#endif
#if SC_RVV_ALWAYS
    v = 1;   /* the build itself is for V: every function may already use it */
#endif
#if SC_RVV
    if (v) f |= CPU_RVV;
#endif
    (void)v;
    return f;
}

#else
static unsigned detect(char *brand, int brand_n) {
    if (brand && brand_n > 0) brand[0] = 0;
    return 0;
}
#endif

const char *cpu_arch(void) {
#if defined(__x86_64__) || defined(_M_X64)
    return "x86_64";
#elif defined(__aarch64__) || defined(_M_ARM64)
    return "aarch64";
#elif defined(__riscv) && defined(__riscv_xlen) && __riscv_xlen == 64
    return "riscv64";
#else
    return "unknown";
#endif
}

/* The cap from SC_SIMD: the features each level keeps. The names of one architecture mean nothing on another, and
 * cap it to the portable C there. */
static unsigned cap_mask(void) {
    const char *e = getenv("SC_SIMD");
    if (!e || !*e) return ~0u;
    if (!strcmp(e, "none") || !strcmp(e, "0") || !strcmp(e, "c")) return 0;
    unsigned sse2 = CPU_SSE2, sse41 = sse2 | CPU_SSSE3 | CPU_SSE41 | CPU_SSE42 | CPU_POPCNT | CPU_PCLMUL;
    if (!strcmp(e, "sse2")) return sse2;
    if (!strcmp(e, "sse41") || !strcmp(e, "sse4.1") || !strcmp(e, "sse42")) return sse41;
    if (!strcmp(e, "avx")) return sse41 | CPU_AVX;
    if (!strcmp(e, "avx2")) return sse41 | CPU_AVX | CPU_AVX2 | CPU_FMA | CPU_BMI2;
    if (!strcmp(e, "neon")) return CPU_NEON | CPU_A64CRC | CPU_A64AES | CPU_A64DOT | CPU_A64SVE;
    if (!strcmp(e, "rvv")) return CPU_RVV | CPU_ZBA | CPU_ZBB | CPU_ZBS;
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
        {CPU_NEON, "NEON"}, {CPU_A64CRC, "CRC32"}, {CPU_A64AES, "AES+PMULL"}, {CPU_A64DOT, "DOTPROD"}, {CPU_A64SVE, "SVE"},
        {CPU_RVV, "V"}, {CPU_ZBA, "Zba"}, {CPU_ZBB, "Zbb"}, {CPU_ZBS, "Zbs"},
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
    if (f & CPU_NEON) return "neon";
    if (f & CPU_RVV) return "rvv";
    return "portable C";
}

void cpu_describe(char *out, int n) {
    char names[200];
    feature_names(detect(NULL, 0), names, sizeof names);
    snprintf(out, (size_t)n, "%s: %s; SIMD paths: %s", cpu_arch(), names, level_name(cpu_features()));
}

/* The processor's name where CPUID (or Windows' registry) gave none: hw.model on the BSDs, /proc/cpuinfo's first
 * name-like line on Linux - "model name" (x86), "Processor" / "Hardware" (older arm kernels), "cpu model" (MIPS),
 * "uarch" (riscv64); an arm64 Linux names no model there, and then there is no name. */
static void system_name(char *out, int n) {
    out[0] = 0;
#if defined(__OpenBSD__) || defined(__FreeBSD__) || defined(__NetBSD__)
    int mib[2] = {CTL_HW, HW_MODEL};
    size_t len = (size_t)n - 1;
    if (sysctl(mib, 2, out, &len, NULL, 0) != 0) len = 0;
    out[len < (size_t)n ? len : (size_t)n - 1] = 0;
#elif !defined(_WIN32)
    static const char *const keys[] = {"model name", "Processor", "Hardware", "cpu model", "uarch"};
    FILE *f = fopen("/proc/cpuinfo", "r");
    if (!f) return;
    char line[256];
    while (!out[0] && fgets(line, sizeof line, f)) {
        char *c = strchr(line, ':');
        for (size_t k = 0; c && k < sizeof keys / sizeof keys[0]; k++)
            if (!strncmp(line, keys[k], strlen(keys[k]))) {
                c++;
                while (*c == ' ' || *c == '\t') c++;
                c[strcspn(c, "\r\n")] = 0;
                snprintf(out, (size_t)n, "%s", c);
                break;
            }
    }
    fclose(f);
#endif
}

/* Worked out once and kept: on OpenBSD the first call is cpu_log's, before the sandbox would refuse the sysctl */
static char g_name[64];
static volatile int g_name_ready;

const char *cpu_name(void) {
    if (!g_name_ready) {
        char b[64];
        detect(b, sizeof b);
        if (!b[0]) system_name(b, sizeof b);
        memcpy(g_name, b, sizeof g_name);
        g_name_ready = 1;
    }
    return g_name;
}

void cpu_log(void) {
    char desc[280];
    const char *name = cpu_name();
    cpu_describe(desc, sizeof desc);
    log_info("cpu: %s%s%s", name, name[0] ? ": " : "", desc);
}
