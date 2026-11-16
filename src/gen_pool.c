/* gen_pool.c - IChunkGenerator.generateChunk on worker threads, a step ahead of the chunk provider (gen.h).
 *
 * The chunk provider is the integrated server's critical path while the player explores: every chunk it loads is
 * generated (2-4 ms), inserted, lit and populated, one after another on the server's thread. Of that, generateChunk
 * is the part that needs nothing from the world: once the structure-map half is hoisted out (gen_warm_structures,
 * which stays where it was), the overworld's, the Nether's and the End's terrain is a function of the seed and the
 * chunk coordinates alone. So the PlayerChunkMap, which knows the order it will ask for chunks in, names the next
 * few here (gen_prefetch), and a small pool of workers - each with a ChunkGenerator instance of its own, built from
 * the same arguments - generates them while the server thread populates the ones before. When world_get_chunk then
 * asks gen_generate_chunk for that chunk, the finished Chunk is handed over instead of being generated again.
 *
 * WHAT HAS TO BE THE SAME. The chunk a worker builds is bit-identical to the one the server's own generator would
 * have built: same code, same seed, and nothing it reads depends on what the instance generated before (the
 * Random is reseeded per chunk; Biome.topBlock, which MapGenCaves.digBlock reads back, is always written earlier in
 * the same chunk for the biomes that write it at all). But generateChunk also LEAVES state behind in the instance
 * that the server's thread reads afterwards, and that has to be exactly what vanilla's single generator would hold:
 *   - the generator's Random, which ChunkGeneratorHell/End.populate and generateStructures use without reseeding
 *     (so a Nether fortress's loot depends on which chunk was generated last), and
 *   - Biome.topBlock / fillerBlock (ChunkGenerator.surf) for the biomes whose genTerrainBlocks writes them, which
 *     WorldGenLakes reads during population.
 * So a job carries both out with the chunk - the Random's state at the end, and the surface entries the chunk's
 * generation wrote with their final values - and gen_pool_take applies them to the server's generator at the
 * moment the chunk is taken, which is the moment the server would have generated it. The order in which chunks
 * are generated on the server's thread, and so every populate decision, is untouched: the pool only changes where
 * the terrain half is computed, never which chunk comes next.
 *
 * WHAT IT COSTS WHEN IT MISSES. A chunk nobody asked the pool for is generated inline as before. One still queued
 * when the server gets to it is taken off the queue and generated inline (a worker that has not started is no
 * help); one being generated is waited for, briefly. A prefetched chunk that is never taken (the player turned
 * round, the chunk was on disk after all) is dropped when it is old. Nothing here allocates or runs until the first
 * gen_prefetch, which only the integrated/dedicated server's PlayerChunkMap calls - the tests that generate
 * terrain directly never start a worker.
 *
 * SAVED CHUNKS. A chunk the PlayerChunkMap is about to ask for that is already saved is not generated but read: the
 * same workers do the region file read, the inflate and the NBT parse for it (gen_prefetch_read), which is most of a
 * chunk load's cost, and world_get_chunk takes the parsed tree (gen_pool_take_read) and does the rest - the data
 * fixer, Chunk construction, entities - on its own thread as before. Nothing can change a saved chunk between the
 * read and the take: saving a chunk takes it being loaded first, and loading it is the take.
 *
 * SC_GEN_WORKERS=N sets the number of workers (0 turns the pool off); the default is 2 on four or more cores, 1 on
 * three and none below. */
#include "gen_biome.h"
#include "world.h"
#include "util.h"
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#include <unistd.h>
#endif

#ifdef _WIN32
typedef CRITICAL_SECTION Mutex;
typedef CONDITION_VARIABLE Cond;
static void mutex_init(Mutex *m) { InitializeCriticalSection(m); }
static void mutex_free(Mutex *m) { DeleteCriticalSection(m); }
static void mutex_lock(Mutex *m) { EnterCriticalSection(m); }
static void mutex_unlock(Mutex *m) { LeaveCriticalSection(m); }
static void cond_init(Cond *c) { InitializeConditionVariable(c); }
static void cond_wait(Cond *c, Mutex *m) { SleepConditionVariableCS(c, m, INFINITE); }
static void cond_wait_ms(Cond *c, Mutex *m, int ms) { SleepConditionVariableCS(c, m, (DWORD)ms); }
static void cond_broadcast(Cond *c) { WakeAllConditionVariable(c); }
typedef HANDLE Thread;
static double mono_time(void) {
    static LARGE_INTEGER freq;
    LARGE_INTEGER now;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&now);
    return (double)now.QuadPart / (double)freq.QuadPart;
}
#else
#include <time.h>
#include <errno.h>
typedef pthread_mutex_t Mutex;
typedef pthread_cond_t Cond;
static void mutex_init(Mutex *m) { pthread_mutex_init(m, NULL); }
static void mutex_free(Mutex *m) { pthread_mutex_destroy(m); }
static void mutex_lock(Mutex *m) { pthread_mutex_lock(m); }
static void mutex_unlock(Mutex *m) { pthread_mutex_unlock(m); }
/* the timed waits run on the monotonic clock where pthreads can be told so (Linux, the BSDs): a wall clock stepped
 * back would stretch a short wait into hours */
#if defined(CLOCK_MONOTONIC) && !defined(__APPLE__)
#define COND_CLOCK CLOCK_MONOTONIC
static void cond_init(Cond *c) {
    pthread_condattr_t a;
    pthread_condattr_init(&a);
    pthread_condattr_setclock(&a, COND_CLOCK);
    pthread_cond_init(c, &a);
    pthread_condattr_destroy(&a);
}
#else
#define COND_CLOCK CLOCK_REALTIME
static void cond_init(Cond *c) { pthread_cond_init(c, NULL); }
#endif
static void cond_wait(Cond *c, Mutex *m) { pthread_cond_wait(c, m); }
static void cond_wait_ms(Cond *c, Mutex *m, int ms) {
    struct timespec ts;
    clock_gettime(COND_CLOCK, &ts);
    ts.tv_nsec += (long)ms * 1000000L;
    ts.tv_sec += ts.tv_nsec / 1000000000L;
    ts.tv_nsec %= 1000000000L;
    pthread_cond_timedwait(c, m, &ts);
}
static void cond_broadcast(Cond *c) { pthread_cond_broadcast(c); }
typedef pthread_t Thread;
static double mono_time(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + ts.tv_nsec * 1e-9;
}
#endif

#define POOL_MAX_WORKERS 4
#define POOL_MAX_JOBS 160         /* queued + finished; a finished chunk is ~100 KB */
#define POOL_STALE_ROUNDS 40      /* a job nobody has asked for again in this many rounds (two seconds) is dropped */
#define POOL_WAIT_MS 20           /* how long the server waits for a chunk a worker is generating */

enum { JOB_QUEUED, JOB_RUNNING, JOB_DONE, JOB_ORPHANED };
enum { KIND_GENERATE, KIND_READ };

/* world.c sets it to region_read_chunk (a program without region files - the generation tests - has none) */
struct Nbt *(*gen_pool_read_fn)(const char *region_dir, int cx, int cz);
/* and this to its Chunk.generateSkylightMap, which ChunkGenerator*.generateChunk ends with */
void (*gen_pool_light_fn)(struct Chunk *c, int has_sky_light);

void gen_pool_set_sky(ChunkGenerator *g, int has_sky_light) { if (g) g->pool_has_sky = has_sky_light != 0; }

typedef struct GenJob {
    int cx, cz, state, kind;
    struct Nbt *nbt;              /* KIND_READ: the parsed chunk, or NULL when the read found nothing */
    unsigned stamp;               /* the prefetch round that last asked for it */
    Chunk *chunk;
    JRandom rand;                 /* the generator's Random after this chunk */
    int ntouched;                 /* Biome.topBlock / fillerBlock written while generating it, final values */
    uint8_t ids[256];
    BiomeSurface vals[256];
    struct GenJob *next;
} GenJob;

struct GenPool {
    Mutex lock;
    Cond work, done;
    GenJob *jobs;                 /* newest first */
    int count, quit, nthreads;
    char region_dir[1100];        /* the World's region directory, for KIND_READ */
    int has_sky;                  /* the World's sky light, for gen_pool_light_fn; -1 before anyone said */
    unsigned round;
    ChunkGenerator *gens[POOL_MAX_WORKERS];
    Thread threads[POOL_MAX_WORKERS];
    struct WorkerArg { ChunkGenerator *g; struct GenPool *pool; } args[POOL_MAX_WORKERS];
    /* counters since the last gen_pool_stats */
    int hits, stolen, waited, missed, dropped, orphaned, reads;
    double wait_s;
};

static int cpu_count(void) {
#ifdef _WIN32
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    return (int)si.dwNumberOfProcessors;
#else
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (int)n : 1;
#endif
}

static int pool_worker_count(void) {
    static int n = -1;
    if (n >= 0) return n;
    const char *e = getenv("SC_GEN_WORKERS");
    if (e && *e) n = atoi(e);
    else {
        int c = cpu_count();
        n = c >= 4 ? 2 : c >= 3 ? 1 : 0;
    }
    if (n < 0) n = 0;
    if (n > POOL_MAX_WORKERS) n = POOL_MAX_WORKERS;
    return n;
}

/* the generators the pool can stand in for: the ones whose generateChunk is a pure function of the seed */
static int pool_eligible(const ChunkGenerator *g) {
    return g->kind == GEN_OVERWORLD || g->kind == GEN_HELL || g->kind == GEN_END;
}

/* a Chunk straight out of gen_chunk_from_primer: sections and nothing else */
static void pool_chunk_free(Chunk *c) {
    for (int i = 0; i < CHUNK_SECTIONS; i++) free(c->sections[i]);
    free(c);
}

static void job_free(GenJob *j) {
    if (j->chunk) pool_chunk_free(j->chunk);
    if (j->nbt) nbt_free(j->nbt);
    free(j);
}

static void unlink_job(GenPool *p, GenJob *j) {
    for (GenJob **pp = &p->jobs; *pp; pp = &(*pp)->next)
        if (*pp == j) { *pp = j->next; p->count--; return; }
}

static GenJob *find_job(GenPool *p, int cx, int cz) {
    for (GenJob *j = p->jobs; j; j = j->next)
        if (j->cx == cx && j->cz == cz && j->state != JOB_ORPHANED) return j;
    return NULL;
}

/* the generation itself, on a worker's own instance; or the read */
static void run_job(GenPool *p, ChunkGenerator *g, GenJob *j, int has_sky) {
    if (j->kind == KIND_READ) {
        j->nbt = gen_pool_read_fn ? gen_pool_read_fn(p->region_dir, j->cx, j->cz) : NULL;
        return;
    }
    memset(g->surf_touched, 0, sizeof g->surf_touched);
    g->track_surf = 1;
    Chunk *c = gen_generate_chunk_direct(g, NULL, j->cx, j->cz);
    g->track_surf = 0;
    if (gen_pool_light_fn && has_sky >= 0) gen_pool_light_fn(c, has_sky);
    j->chunk = c;
    j->rand = g->rand;
    j->ntouched = 0;
    for (int i = 0; i < 256; i++)
        if (g->surf_touched[i]) { j->ids[j->ntouched] = (uint8_t)i; j->vals[j->ntouched] = g->surf[i]; j->ntouched++; }
}

#ifdef _WIN32
static DWORD WINAPI worker_main(LPVOID arg)
#else
static void *worker_main(void *arg)
#endif
{
    ChunkGenerator *g = ((struct WorkerArg *)arg)->g;
    GenPool *p = ((struct WorkerArg *)arg)->pool;
    mutex_lock(&p->lock);
    for (;;) {
        GenJob *best = NULL;
        while (!p->quit) {
            /* the most recently asked-for job, and among those the one asked for first: the PlayerChunkMap names
             * chunks nearest first, and a job the player has left behind loses to the new round's */
            best = NULL;
            for (GenJob *j = p->jobs; j; j = j->next)
                if (j->state == JOB_QUEUED && (!best || j->stamp >= best->stamp)) best = j;
            if (best) break;
            cond_wait(&p->work, &p->lock);
        }
        if (p->quit) break;
        best->state = JOB_RUNNING;
        int has_sky = p->has_sky;
        mutex_unlock(&p->lock);
        run_job(p, g, best, has_sky);
        mutex_lock(&p->lock);
        if (best->state == JOB_ORPHANED) {      /* the server gave up waiting and generated it itself */
            unlink_job(p, best);
            job_free(best);
        } else {
            best->state = JOB_DONE;
        }
        cond_broadcast(&p->done);
    }
    mutex_unlock(&p->lock);
#ifdef _WIN32
    return 0;
#else
    return NULL;
#endif
}

static GenPool *pool_start(ChunkGenerator *g) {
    int n = pool_worker_count();
    if (n <= 0 || !pool_eligible(g) || !g->create_name) return NULL;
    GenPool *p = xcalloc(1, sizeof *p);
    p->has_sky = -1;
    mutex_init(&p->lock);
    cond_init(&p->work);
    cond_init(&p->done);
    for (int i = 0; i < n; i++) {
        /* the same arguments as the server's generator: gen_create runs gen_prewarm, on this thread, first */
        ChunkGenerator *wg = gen_create(g->create_name, g->options, g->seed, g->create_dimension, g->map_features);
        if (!wg) break;
        p->gens[i] = wg;
        p->args[i].g = wg;
        p->args[i].pool = p;
#ifdef _WIN32
        HANDLE h = CreateThread(NULL, 0, worker_main, &p->args[i], 0, NULL);
        if (!h) { gen_destroy(wg); p->gens[i] = NULL; break; }
        p->threads[i] = h;
#else
        if (pthread_create(&p->threads[i], NULL, worker_main, &p->args[i]) != 0) { gen_destroy(wg); p->gens[i] = NULL; break; }
#endif
        p->nthreads++;
    }
    if (!p->nthreads) {
        mutex_free(&p->lock);
        free(p);
        return NULL;
    }
    log_info("gen: %d terrain generation worker(s) for dimension %d", p->nthreads, g->dimension);
    return p;
}

void gen_pool_free(ChunkGenerator *g) {
    GenPool *p = g->pool;
    if (!p) return;
    mutex_lock(&p->lock);
    p->quit = 1;
    cond_broadcast(&p->work);
    mutex_unlock(&p->lock);
    for (int i = 0; i < p->nthreads; i++) {
#ifdef _WIN32
        WaitForSingleObject(p->threads[i], INFINITE);
        CloseHandle(p->threads[i]);
#else
        pthread_join(p->threads[i], NULL);
#endif
        gen_destroy(p->gens[i]);
    }
    while (p->jobs) {
        GenJob *j = p->jobs;
        p->jobs = j->next;
        job_free(j);
    }
    mutex_free(&p->lock);
    free(p);
    g->pool = NULL;
}

void gen_prefetch_round(ChunkGenerator *g) {
    if (!g || !g->pool) return;
    GenPool *p = g->pool;
    mutex_lock(&p->lock);
    p->round++;
    /* drop what nobody has asked for in a while: queued work that is no longer wanted, and chunks that were
     * generated for a turn the player did not take */
    for (GenJob **pp = &p->jobs; *pp; ) {
        GenJob *j = *pp;
        if ((j->state == JOB_QUEUED || j->state == JOB_DONE) && p->round - j->stamp > POOL_STALE_ROUNDS) {
            *pp = j->next;
            p->count--;
            p->dropped++;
            job_free(j);
            continue;
        }
        pp = &j->next;
    }
    mutex_unlock(&p->lock);
}

static void prefetch(ChunkGenerator *g, int cx, int cz, int kind, const char *region_dir) {
    if (!g || !pool_eligible(g)) return;
    if (!g->pool) {
        if (g->pool_failed) return;
        g->pool = pool_start(g);
        if (!g->pool) { g->pool_failed = 1; return; }
    }
    GenPool *p = g->pool;
    mutex_lock(&p->lock);
    if (region_dir && strcmp(p->region_dir, region_dir)) snprintf(p->region_dir, sizeof p->region_dir, "%s", region_dir);
    if (kind == KIND_GENERATE) p->has_sky = g->pool_has_sky;
    GenJob *j = find_job(p, cx, cz);
    if (j) {
        j->stamp = p->round;
    } else if (p->count < POOL_MAX_JOBS) {
        j = xcalloc(1, sizeof *j);
        j->cx = cx;
        j->cz = cz;
        j->kind = kind;
        j->stamp = p->round;
        j->state = JOB_QUEUED;
        j->next = p->jobs;
        p->jobs = j;
        p->count++;
        cond_broadcast(&p->work);
    }
    mutex_unlock(&p->lock);
}

void gen_prefetch(ChunkGenerator *g, int cx, int cz) {
    if (gen_events_need_inline(g)) return;          /* Forge generation events: gen_generate_chunk does it inline */
    prefetch(g, cx, cz, KIND_GENERATE, NULL);
}

void gen_prefetch_read(ChunkGenerator *g, const char *region_dir, int cx, int cz) {
    if (gen_pool_read_fn) prefetch(g, cx, cz, KIND_READ, region_dir);
}

/* the job for (cx, cz) once it is finished, unlinked; NULL (and the job dropped, or left to its worker) when the caller
 * is better off doing the work itself */
static GenJob *take_job(GenPool *p, int cx, int cz, int kind) {
    mutex_lock(&p->lock);
    GenJob *j = find_job(p, cx, cz);
    if (!j || j->kind != kind) { if (kind == KIND_GENERATE) p->missed++; mutex_unlock(&p->lock); return NULL; }
    if (j->state == JOB_QUEUED) {
        /* no worker has started it: doing it here is quicker than waking one and waiting */
        unlink_job(p, j);
        p->stolen++;
        mutex_unlock(&p->lock);
        job_free(j);
        return NULL;
    }
    if (j->state == JOB_RUNNING) {
        double t0 = mono_time(), left = POOL_WAIT_MS;
        while (j->state == JOB_RUNNING && left > 0) {
            cond_wait_ms(&p->done, &p->lock, (int)left + 1);
            left = POOL_WAIT_MS - (mono_time() - t0) * 1000.0;
        }
        p->waited++;
        p->wait_s += mono_time() - t0;
        if (j->state == JOB_RUNNING) {
            /* a starved worker: do it here, and let the worker throw its copy away */
            j->state = JOB_ORPHANED;
            p->orphaned++;
            mutex_unlock(&p->lock);
            return NULL;
        }
    }
    unlink_job(p, j);
    if (kind == KIND_GENERATE) p->hits++;
    else p->reads++;
    mutex_unlock(&p->lock);
    return j;
}

/* gen_generate_chunk's first stop: the chunk a worker made for (cx, cz), with the state its generation left in the
 * worker's instance moved over to the server's, or NULL when the caller has to generate it itself. */
Chunk *gen_pool_take(ChunkGenerator *g, int cx, int cz) {
    GenJob *j = g->pool ? take_job(g->pool, cx, cz, KIND_GENERATE) : NULL;
    if (!j) return NULL;
    Chunk *c = j->chunk;
    j->chunk = NULL;
    g->rand = j->rand;
    for (int i = 0; i < j->ntouched; i++) g->surf[j->ids[i]] = j->vals[i];
    free(j);
    return c;
}

/* world_get_chunk's: the chunk's parsed NBT a worker read ahead of time. *found is 1 when that read was made, and
 * the NULL it returns then means the chunk was not there after all. */
struct Nbt *gen_pool_take_read(ChunkGenerator *g, int cx, int cz, int *found) {
    GenJob *j = g && g->pool ? take_job(g->pool, cx, cz, KIND_READ) : NULL;
    *found = j != NULL;
    if (!j) return NULL;
    struct Nbt *t = j->nbt;
    j->nbt = NULL;
    free(j);
    return t;
}

void gen_pool_stats(ChunkGenerator *g, int *hits, int *stolen, int *waited, int *missed, int *dropped, double *wait_s) {
    GenPool *p = g ? g->pool : NULL;
    *hits = *stolen = *waited = *missed = *dropped = 0;
    *wait_s = 0;
    if (!p) return;
    mutex_lock(&p->lock);
    *hits = p->hits + p->reads; *stolen = p->stolen; *waited = p->waited; *missed = p->missed; *dropped = p->dropped;
    *wait_s = p->wait_s;
    p->hits = p->stolen = p->waited = p->missed = p->dropped = p->orphaned = p->reads = 0;
    p->wait_s = 0;
    mutex_unlock(&p->lock);
}
