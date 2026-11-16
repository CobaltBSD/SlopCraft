/* sc_thread.h - the few threading primitives the engine's worker code needs, as static inline functions over Win32
 * and POSIX threads: a mutex, a condition variable, a joinable thread, the processor count and a monotonic clock.
 *
 * Several older files (region.c, gen_pool.c, render_chunks.c) carry private copies of the same wrappers; this header
 * is what new worker code includes instead (the asset prefetch in assets.c, the particle and texture workers). It
 * is header-only so that nothing that links a subset of the objects (the tests, the dedicated server) has one more
 * object file to name.
 *
 * Nothing here decides *what* runs on a worker. The rule every user of it keeps is the one vanilla's own threads
 * keep: a worker computes a value from inputs nobody else is writing, and the thread that owns the state applies
 * the value at the moment the single-threaded code would have computed it - so the order and the results are the
 * same as without the worker. */
#ifndef SC_THREAD_H
#define SC_THREAD_H

#include <stdlib.h>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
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
static inline void sc_cond_init(ScCond *c) { InitializeConditionVariable(c); }
static inline void sc_cond_free(ScCond *c) { (void)c; }
static inline void sc_cond_wait(ScCond *c, ScMutex *m) { SleepConditionVariableCS(c, m, INFINITE); }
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
static inline void sc_cond_init(ScCond *c) { pthread_cond_init(c, NULL); }
static inline void sc_cond_free(ScCond *c) { pthread_cond_destroy(c); }
static inline void sc_cond_wait(ScCond *c, ScMutex *m) { pthread_cond_wait(c, m); }
static inline void sc_cond_signal(ScCond *c) { pthread_cond_signal(c); }
static inline void sc_cond_broadcast(ScCond *c) { pthread_cond_broadcast(c); }
#endif

/* sc_thread_start: fn(arg) on a new thread; 1 on success. sc_thread_join waits for it and releases the handle. */
typedef struct { void (*fn)(void *); void *arg; } ScThreadStart;
#ifdef _WIN32
static inline DWORD WINAPI sc_thread_trampoline(LPVOID p) {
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
static inline int sc_thread_start(ScThread *t, void (*fn)(void *), void *arg) {
    ScThreadStart *s = malloc(sizeof *s);
    if (!s) return 0;
    s->fn = fn;
    s->arg = arg;
#ifdef _WIN32
    *t = CreateThread(NULL, 0, sc_thread_trampoline, s, 0, NULL);
    if (!*t) { free(s); return 0; }
#else
    if (pthread_create(t, NULL, sc_thread_trampoline, s) != 0) { free(s); return 0; }
#endif
    return 1;
}
static inline void sc_thread_join(ScThread *t) {
#ifdef _WIN32
    WaitForSingleObject(*t, INFINITE);
    CloseHandle(*t);
#else
    pthread_join(*t, NULL);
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

/* seconds on a monotonic clock, for the workers' own statistics */
static inline double sc_mono_time(void) {
#ifdef _WIN32
    LARGE_INTEGER f, n;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&n);
    return (double)n.QuadPart / (double)f.QuadPart;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
#endif
}

#endif
