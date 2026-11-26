/* sc_thread.h - the few threading primitives the engine's worker code needs, as static inline functions over Win32
 * and POSIX threads: a mutex, a condition variable (with a timed wait), a joinable thread, the processor count, a
 * monotonic clock and a sleep.
 *
 * It is the one threading layer: the worker code includes it (the asset prefetch in assets.c, the particle and
 * texture workers, the connection writer in net_protocol.c, the chunk writer and compressors in region.c, the terrain
 * generation workers in gen_pool.c, the chunk batcher threads in render_chunks.c), and the two older handle-based
 * APIs are built on it - net.h's NetThread / NetMutex (src/net_socket.c) and audio.h's AudioThread / AudioMutex
 * (src/audio_thread.inc, which every audio backend includes). It is header-only so that nothing that links a subset
 * of the objects (the tests, the dedicated server) has one more object file to name, and so that a lock or an
 * unlock stays an inlined call into the system.
 *
 * Nothing here decides *what* runs on a worker. The rule every user of it keeps is the one vanilla's own threads
 * keep: a worker computes a value from inputs nobody else is writing, and the thread that owns the state applies
 * the value at the moment the single-threaded code would have computed it - so the order and the results are the
 * same as without the worker. */
#ifndef SC_THREAD_H
#define SC_THREAD_H

#include <stddef.h>
#include <stdlib.h>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <process.h>    /* _beginthreadex */
#else
#include <errno.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>
#endif

#ifdef _WIN32
typedef CRITICAL_SECTION ScMutex;
typedef CONDITION_VARIABLE ScCond;
typedef HANDLE ScThread;
static inline void sc_mutex_init(ScMutex *m) { InitializeCriticalSection(m); }
static inline void sc_rmutex_init(ScMutex *m) { InitializeCriticalSection(m); }   /* a critical section is recursive */
static inline void sc_mutex_free(ScMutex *m) { DeleteCriticalSection(m); }
static inline void sc_mutex_lock(ScMutex *m) { EnterCriticalSection(m); }
static inline void sc_mutex_unlock(ScMutex *m) { LeaveCriticalSection(m); }
static inline int sc_mutex_trylock(ScMutex *m) { return TryEnterCriticalSection(m) != 0; }   /* 1 when taken */
static inline void sc_cond_init(ScCond *c) { InitializeConditionVariable(c); }
static inline void sc_cond_free(ScCond *c) { (void)c; }
static inline void sc_cond_wait(ScCond *c, ScMutex *m) { SleepConditionVariableCS(c, m, INFINITE); }
/* sc_cond_wait for at most ms milliseconds: 0 when the time ran out, 1 when woken (spuriously or not) */
static inline int sc_cond_wait_ms(ScCond *c, ScMutex *m, int ms) {
    if (SleepConditionVariableCS(c, m, (DWORD)(ms < 0 ? 0 : ms))) return 1;
    return GetLastError() != ERROR_TIMEOUT;
}
static inline void sc_cond_signal(ScCond *c) { WakeConditionVariable(c); }
static inline void sc_cond_broadcast(ScCond *c) { WakeAllConditionVariable(c); }
#else
typedef pthread_mutex_t ScMutex;
typedef pthread_cond_t ScCond;
typedef pthread_t ScThread;
static inline void sc_mutex_init(ScMutex *m) { pthread_mutex_init(m, NULL); }
static inline void sc_rmutex_init(ScMutex *m) {      /* the same thread may take it again */
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(m, &a);
    pthread_mutexattr_destroy(&a);
}
static inline void sc_mutex_free(ScMutex *m) { pthread_mutex_destroy(m); }
static inline void sc_mutex_lock(ScMutex *m) { pthread_mutex_lock(m); }
static inline void sc_mutex_unlock(ScMutex *m) { pthread_mutex_unlock(m); }
static inline int sc_mutex_trylock(ScMutex *m) { return pthread_mutex_trylock(m) == 0; }   /* 1 when taken */
/* The timed wait runs on the monotonic clock where pthreads can be told so (Linux, the BSDs): on the wall clock, a
 * clock stepped back while a thread waits would stretch a 20 ms wait into hours. Every condition variable is made
 * that way, timed waits or not; the untimed ones do not notice. */
#if defined(CLOCK_MONOTONIC) && !defined(__APPLE__)
#define SC_COND_CLOCK CLOCK_MONOTONIC
static inline void sc_cond_init(ScCond *c) {
    pthread_condattr_t a;
    pthread_condattr_init(&a);
    pthread_condattr_setclock(&a, SC_COND_CLOCK);
    pthread_cond_init(c, &a);
    pthread_condattr_destroy(&a);
}
#else
#define SC_COND_CLOCK CLOCK_REALTIME
static inline void sc_cond_init(ScCond *c) { pthread_cond_init(c, NULL); }
#endif
static inline void sc_cond_free(ScCond *c) { pthread_cond_destroy(c); }
static inline void sc_cond_wait(ScCond *c, ScMutex *m) { pthread_cond_wait(c, m); }
/* sc_cond_wait for at most ms milliseconds: 0 when the time ran out, 1 when woken (spuriously or not) */
static inline int sc_cond_wait_ms(ScCond *c, ScMutex *m, int ms) {
    struct timespec ts;
    if (ms < 0) ms = 0;
    clock_gettime(SC_COND_CLOCK, &ts);
    ts.tv_sec += ms / 1000;
    ts.tv_nsec += (long)(ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
    return pthread_cond_timedwait(c, m, &ts) != ETIMEDOUT;
}
static inline void sc_cond_signal(ScCond *c) { pthread_cond_signal(c); }
static inline void sc_cond_broadcast(ScCond *c) { pthread_cond_broadcast(c); }
#endif

/* sc_thread_start: fn(arg) on a new thread; 1 on success. sc_thread_start_stack is the same with a stack of `stack`
 * bytes instead of the system's default (0 keeps the default); on Windows that is reserved address space, committed
 * only as it is used. sc_thread_join waits for the thread and releases the handle; sc_thread_detach releases the
 * handle and lets the thread run to completion on its own. sc_thread_is_current: the caller is that thread. */
typedef struct { void (*fn)(void *); void *arg; } ScThreadStart;
#ifdef _WIN32
static inline unsigned __stdcall sc_thread_trampoline(void *p) {
    ScThreadStart s = *(ScThreadStart *)p;
    free(p);
    s.fn(s.arg);
    return 0;
}
#else
static inline void *sc_thread_trampoline(void *p) {
    ScThreadStart s = *(ScThreadStart *)p;
    free(p);
    s.fn(s.arg);
    return NULL;
}
#endif
static inline int sc_thread_start_stack(ScThread *t, void (*fn)(void *), void *arg, size_t stack) {
    ScThreadStart *s = malloc(sizeof *s);
    if (!s) return 0;
    s->fn = fn;
    s->arg = arg;
#ifdef _WIN32
    /* _beginthreadex rather than CreateThread: it sets up the C runtime's per-thread state for the new thread */
    *t = (HANDLE)_beginthreadex(NULL, (unsigned)stack, sc_thread_trampoline, s,
                                stack ? STACK_SIZE_PARAM_IS_A_RESERVATION : 0, NULL);
    if (!*t) { free(s); return 0; }
#else
    {
        pthread_attr_t at;
        int rc;
        pthread_attr_init(&at);
        if (stack) pthread_attr_setstacksize(&at, stack);
        rc = pthread_create(t, &at, sc_thread_trampoline, s);
        pthread_attr_destroy(&at);
        if (rc != 0) { free(s); return 0; }
    }
#endif
    return 1;
}
static inline int sc_thread_start(ScThread *t, void (*fn)(void *), void *arg) {
    return sc_thread_start_stack(t, fn, arg, 0);
}
static inline void sc_thread_join(ScThread *t) {
#ifdef _WIN32
    WaitForSingleObject(*t, INFINITE);
    CloseHandle(*t);
#else
    pthread_join(*t, NULL);
#endif
}
static inline void sc_thread_detach(ScThread *t) {
#ifdef _WIN32
    CloseHandle(*t);
#else
    pthread_detach(*t);
#endif
}
static inline int sc_thread_is_current(const ScThread *t) {
#ifdef _WIN32
    return GetThreadId(*t) == GetCurrentThreadId();
#else
    return pthread_equal(pthread_self(), *t) != 0;
#endif
}

/* the number of processors the process may run on (1 when it cannot be told) */
static inline int sc_cpu_count(void) {
#ifdef _WIN32
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    return si.dwNumberOfProcessors > 0 ? (int)si.dwNumberOfProcessors : 1;
#else
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (int)n : 1;
#endif
}

/* seconds on a monotonic clock, from an arbitrary origin */
static inline double sc_mono_time(void) {
#ifdef _WIN32
    static LARGE_INTEGER f;     /* fixed at boot: two threads racing on the first call store the same value */
    LARGE_INTEGER n;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&n);
    return (double)n.QuadPart / (double)f.QuadPart;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
#endif
}

/* Sleeps ms milliseconds (a negative ms counts as 0). 0 gives up the rest of the time slice: Sleep(0) on Windows, a
 * zero nanosleep elsewhere. A signal that arrives meanwhile does not cut the sleep short. */
static inline void sc_sleep_ms(int ms) {
    if (ms < 0) ms = 0;
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    {
        struct timespec ts;
        ts.tv_sec = ms / 1000;
        ts.tv_nsec = (long)(ms % 1000) * 1000000L;
        while (nanosleep(&ts, &ts) == -1 && errno == EINTR) {}
    }
#endif
}

#endif
