/* audio_sndio.c - sndio output backend (OpenBSD, and any system with libsndio).
 * A thread asks the mix callback for a block of audio and writes it with sio_write, reopening the device if it
 * disconnects (sio_eof). Link with -lsndio -lpthread. */
#ifndef _WIN32
#include <sndio.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "audio.h"

#define PERIOD_FRAMES 512

static struct {
    struct sio_hdl *hdl;
    pthread_t thread;
    int thread_started;
    volatile int quit;
    AudioMixCallback cb;
    void *user;
    int rate;
    int open;
} S;

/* sio_open + sio_setpar for stereo signed 16-bit at `rate`; returns 1 on success */
static int sndio_configure(int rate) {
    struct sio_par par;
    S.hdl = sio_open(SIO_DEVANY, SIO_PLAY, 0);
    if (!S.hdl) return 0;
    sio_initpar(&par);
    par.bits = 16;
    par.bps = 2;
    par.sig = 1;
    par.le = SIO_LE_NATIVE;
    par.pchan = 2;
    par.rate = (unsigned int)rate;
    par.appbufsz = (unsigned int)(rate / 20);        /* ~50 ms, like the other backends */
    par.round = PERIOD_FRAMES;
    if (!sio_setpar(S.hdl, &par) || !sio_getpar(S.hdl, &par) ||
        par.bits != 16 || par.bps != 2 || par.sig != 1 || par.le != SIO_LE_NATIVE || par.pchan != 2) {
        sio_close(S.hdl);
        S.hdl = NULL;
        return 0;
    }
    /* sndio may hand back a nearby rate; the mixer is resampled by sound.c for its own rate, so accept
     * anything within 1% and keep the device rate. */
    if (par.rate < (unsigned)rate - (unsigned)rate / 100 || par.rate > (unsigned)rate + (unsigned)rate / 100) {
        sio_close(S.hdl);
        S.hdl = NULL;
        return 0;
    }
    if (!sio_start(S.hdl)) {
        sio_close(S.hdl);
        S.hdl = NULL;
        return 0;
    }
    return 1;
}

static void *sndio_thread(void *arg) {
    (void)arg;
    int16_t buf[PERIOD_FRAMES * 2];
    while (!S.quit) {
        S.cb(S.user, buf, PERIOD_FRAMES);
        const unsigned char *p = (const unsigned char *)buf;
        size_t left = sizeof buf;
        while (left > 0 && !S.quit) {
            size_t n = sio_write(S.hdl, p, left);
            if (n == 0) {
                if (!sio_eof(S.hdl)) continue;
                /* the device went away (server restart, device unplugged): try to reopen once per 200 ms */
                sio_close(S.hdl);
                S.hdl = NULL;
                struct timespec ts = {0, 200 * 1000000L};
                nanosleep(&ts, NULL);
                if (S.quit || !sndio_configure(S.rate)) return NULL;
                break;
            }
            p += n;
            left -= n;
        }
    }
    return NULL;
}

int audio_device_open(int rate, AudioMixCallback cb, void *user) {
    if (S.open) return 1;
    memset(&S, 0, sizeof S);
    S.rate = rate;
    if (!sndio_configure(rate)) return 0;
    S.cb = cb;
    S.user = user;
    S.open = 1;
    if (pthread_create(&S.thread, NULL, sndio_thread, NULL) != 0) {
        sio_close(S.hdl);
        memset(&S, 0, sizeof S);
        return 0;
    }
    S.thread_started = 1;
    return 1;
}

void audio_device_close(void) {
    if (!S.open) return;
    S.quit = 1;
    if (S.thread_started) pthread_join(S.thread, NULL);
    if (S.hdl) {
        sio_stop(S.hdl);
        sio_close(S.hdl);
    }
    memset(&S, 0, sizeof S);
}

struct AudioMutex { pthread_mutex_t m; };

AudioMutex *audio_mutex_create(void) {
    AudioMutex *m = malloc(sizeof *m);
    if (m && pthread_mutex_init(&m->m, NULL) != 0) { free(m); return NULL; }
    return m;
}
void audio_mutex_destroy(AudioMutex *m) { if (m) { pthread_mutex_destroy(&m->m); free(m); } }
void audio_mutex_lock(AudioMutex *m) { pthread_mutex_lock(&m->m); }
void audio_mutex_unlock(AudioMutex *m) { pthread_mutex_unlock(&m->m); }

struct AudioThread { pthread_t t; void (*fn)(void *); void *arg; };

static void *thread_trampoline(void *p) {
    AudioThread *t = p;
    t->fn(t->arg);
    return NULL;
}

AudioThread *audio_thread_start(void (*fn)(void *arg), void *arg) {
    AudioThread *t = malloc(sizeof *t);
    if (!t) return NULL;
    t->fn = fn; t->arg = arg;
    if (pthread_create(&t->t, NULL, thread_trampoline, t) != 0) { free(t); return NULL; }
    return t;
}

void audio_thread_join(AudioThread *t) {
    if (!t) return;
    pthread_join(t->t, NULL);
    free(t);
}

void audio_sleep_ms(int ms) {
    if (ms < 0) ms = 0;
    struct timespec ts = {ms / 1000, (long)(ms % 1000) * 1000000L};
    nanosleep(&ts, NULL);
}

double audio_time_seconds(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

#else
typedef int audio_sndio_unused;
#endif /* !_WIN32 */
