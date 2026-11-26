/* compat.h - what the engine needs that C99 does not have, in one place.
 *
 * The tree is C99 (the Makefile's -std=c99, and it compiles clean with -pedantic under clang and gcc). Five things a
 * game engine needs are not in C99 at all, and every use of them in src/ goes through the names below, so that the
 * rest of the code is plain C99 and a port to a compiler without GNU C's extensions changes this file only:
 *
 *   SC_THREAD_LOCAL     thread-local storage: per-thread scratch buffers and caches of code that the client and
 *                       the integrated server run at the same time. __thread on gcc and clang (and every compiler
 *                       that defines __GNUC__), __declspec(thread) on MSVC, C11's _Thread_local elsewhere.
 *   sc_atomic_*         atomic loads, stores, exchanges and read-modify-writes on ordinary (non-_Atomic) objects,
 *   sc_sync_*           with the memory orders SC_ATOMIC_*: the GNU builtins of the same names (__atomic_*,
 *                       __sync_*) on gcc and clang, so the generated code is exactly what it was. A compiler without
 *                       them but with C23 (<stdatomic.h> and typeof) gets the C23 generic functions through a cast to
 *                       the _Atomic type, which every implementation that has it lays out like the plain type; one
 *                       with neither (MSVC in C mode) stops here with an error naming this file - the Interlocked*
 *                       functions are the way to fill it in.
 *   SC_WEAK             a weak declaration: the link decoupling util.h describes (a program that links without the
 *                       module behind it). Without the attribute the declaration is an ordinary one, which a program
 *                       that links every module (the client, the server) does not notice.
 *   SC_CONSTRUCTOR      a function run before main: there is no portable spelling, so a compiler without one is an
 *                       error here rather than a function that silently never runs.
 *   SC_NOINLINE, SC_NORETURN   hints; empty (or C11's _Noreturn) where the compiler has no spelling for them.
 *   sc_ctz, sc_ctzll, sc_bswap64, sc_prefetch, sc_return_address
 *                       bit scans, a byte swap, a prefetch hint and the caller's return address: the compiler's
 *                       builtins (one instruction each) where it has them, plain C otherwise. sc_ctz and sc_ctzll are
 *                       undefined for 0, as the builtins are; the prefetch is a no-op without one, and the return
 *                       address NULL (it only feeds the memory tracker's stacks, util.c).
 *
 * Not here, because they already sit behind a header of their own: the SIMD intrinsics and the per-function target
 * attributes (cpu.h, CPU_TARGET / CPU_RVV_TARGET, with the portable C as the fallback everywhere), x86's xgetbv
 * (cpu.c, inside SC_X86_SIMD) and entity.h's call-site cache for entity_is_type, a GNU statement expression behind
 * its own #if with the plain function call as the fallback. #pragma STDC FP_CONTRACT is C99 itself. */
#ifndef SC_COMPAT_H
#define SC_COMPAT_H

#include <stddef.h>
#include <stdint.h>

#ifndef SC_GNUC   /* -DSC_GNUC=0 tries the fallbacks with gcc or clang */
#if defined(__GNUC__) || defined(__clang__)
#define SC_GNUC 1
#else
#define SC_GNUC 0
#endif
#endif

/* ---- thread-local storage ---- */
#if SC_GNUC
#define SC_THREAD_LOCAL __thread
#elif defined(_MSC_VER)
#define SC_THREAD_LOCAL __declspec(thread)
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
#define SC_THREAD_LOCAL _Thread_local
#else
#error "compat.h: no thread-local storage with this compiler (SC_THREAD_LOCAL)"
#endif

/* ---- atomics ---- */
#if SC_GNUC
#define SC_ATOMIC_RELAXED __ATOMIC_RELAXED
#define SC_ATOMIC_ACQUIRE __ATOMIC_ACQUIRE
#define SC_ATOMIC_RELEASE __ATOMIC_RELEASE
#define SC_ATOMIC_ACQ_REL __ATOMIC_ACQ_REL
#define SC_ATOMIC_SEQ_CST __ATOMIC_SEQ_CST
#define sc_atomic_load_n(p, o) __atomic_load_n(p, o)
#define sc_atomic_store_n(p, v, o) __atomic_store_n(p, v, o)
#define sc_atomic_exchange_n(p, v, o) __atomic_exchange_n(p, v, o)
#define sc_atomic_compare_exchange_n(p, e, v, weak, s, f) __atomic_compare_exchange_n(p, e, v, weak, s, f)
#define sc_atomic_add_fetch(p, v, o) __atomic_add_fetch(p, v, o)
#define sc_atomic_sub_fetch(p, v, o) __atomic_sub_fetch(p, v, o)
#define sc_atomic_fetch_add(p, v, o) __atomic_fetch_add(p, v, o)
/* the legacy full-barrier forms, kept as such where the code used them */
#define sc_sync_add_and_fetch(p, v) __sync_add_and_fetch(p, v)
#define sc_sync_bool_compare_and_swap(p, o, n) __sync_bool_compare_and_swap(p, o, n)
#define sc_sync_lock_test_and_set(p, v) __sync_lock_test_and_set(p, v)
#define sc_sync_lock_release(p) __sync_lock_release(p)
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 202311L && !defined(__STDC_NO_ATOMICS__)
#include <stdatomic.h>
#define SC_ATOMIC_RELAXED memory_order_relaxed
#define SC_ATOMIC_ACQUIRE memory_order_acquire
#define SC_ATOMIC_RELEASE memory_order_release
#define SC_ATOMIC_ACQ_REL memory_order_acq_rel
#define SC_ATOMIC_SEQ_CST memory_order_seq_cst
#define SC_ATOMIC_PTR(p) ((_Atomic typeof(*(p)) *)(p))
#define sc_atomic_load_n(p, o) atomic_load_explicit(SC_ATOMIC_PTR(p), o)
#define sc_atomic_store_n(p, v, o) atomic_store_explicit(SC_ATOMIC_PTR(p), v, o)
#define sc_atomic_exchange_n(p, v, o) atomic_exchange_explicit(SC_ATOMIC_PTR(p), v, o)
#define sc_atomic_compare_exchange_n(p, e, v, weak, s, f) \
    ((weak) ? atomic_compare_exchange_weak_explicit(SC_ATOMIC_PTR(p), e, v, s, f) \
            : atomic_compare_exchange_strong_explicit(SC_ATOMIC_PTR(p), e, v, s, f))
#define sc_atomic_add_fetch(p, v, o) (atomic_fetch_add_explicit(SC_ATOMIC_PTR(p), v, o) + (v))
#define sc_atomic_sub_fetch(p, v, o) (atomic_fetch_sub_explicit(SC_ATOMIC_PTR(p), v, o) - (v))
#define sc_atomic_fetch_add(p, v, o) atomic_fetch_add_explicit(SC_ATOMIC_PTR(p), v, o)
#define sc_sync_add_and_fetch(p, v) sc_atomic_add_fetch(p, v, memory_order_seq_cst)
#define sc_sync_bool_compare_and_swap(p, o, n) \
    atomic_compare_exchange_strong(SC_ATOMIC_PTR(p), &(typeof_unqual(*(p))){o}, n)
#define sc_sync_lock_test_and_set(p, v) atomic_exchange_explicit(SC_ATOMIC_PTR(p), v, memory_order_acquire)
#define sc_sync_lock_release(p) atomic_store_explicit(SC_ATOMIC_PTR(p), 0, memory_order_release)
#else
#error "compat.h: no atomic operations with this compiler (sc_atomic_*: GNU builtins or C23 <stdatomic.h>)"
#endif

/* ---- linkage and function attributes ---- */
#if SC_GNUC
#define SC_WEAK __attribute__((weak))
#define SC_CONSTRUCTOR __attribute__((constructor))
#define SC_NOINLINE __attribute__((noinline))
#define SC_NORETURN __attribute__((noreturn))
#else
#define SC_WEAK   /* an ordinary declaration: a test of it is always true, so the module must be linked */
#define SC_CONSTRUCTOR SC_CONSTRUCTOR_needs_a_compiler_with_constructor_functions
#if defined(_MSC_VER)
#define SC_NOINLINE __declspec(noinline)
#define SC_NORETURN __declspec(noreturn)
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
#define SC_NOINLINE
#define SC_NORETURN _Noreturn
#else
#define SC_NOINLINE
#define SC_NORETURN
#endif
#endif

/* ---- bit scans, byte swap, prefetch, return address ---- */
#if SC_GNUC
#define sc_ctz(x) __builtin_ctz(x)
#define sc_ctzll(x) __builtin_ctzll(x)
#define sc_bswap64(x) __builtin_bswap64(x)
#define sc_prefetch(...) __builtin_prefetch(__VA_ARGS__)
#define sc_return_address(n) __builtin_return_address(n)
#else
static inline int sc_ctz(unsigned x) { int n = 0; while (!(x & 1u)) { x >>= 1; n++; } return n; }
static inline int sc_ctzll(unsigned long long x) { int n = 0; while (!(x & 1u)) { x >>= 1; n++; } return n; }
static inline uint64_t sc_bswap64(uint64_t x) {
    x = (x >> 32) | (x << 32);
    x = ((x & 0xffff0000ffff0000ull) >> 16) | ((x & 0x0000ffff0000ffffull) << 16);
    return ((x & 0xff00ff00ff00ff00ull) >> 8) | ((x & 0x00ff00ff00ff00ffull) << 8);
}
static inline void sc_prefetch_args(const void *p, ...) { (void)p; }
#define sc_prefetch(...) sc_prefetch_args(__VA_ARGS__)
#define sc_return_address(n) ((void *)0)
#endif

#endif
