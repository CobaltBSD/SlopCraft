/* audio_alsa.c - ALSA output backend for Linux (and other non-Windows systems with ALSA).
 * A thread repeatedly asks the mix callback for a period of audio and writes it with snd_pcm_writei,
 * recovering from underruns. Link with -lasound -lpthread. */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#include <alsa/asoundlib.h>
#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "audio.h"

#define PERIOD_FRAMES 512

static struct {
    snd_pcm_t *pcm;
    pthread_t thread;
    int thread_started;
    volatile int quit;
    AudioMixCallback cb;
    void *user;
    int open;
} L;

static void *alsa_thread(void *arg) {
    (void)arg;
    int16_t buf[PERIOD_FRAMES * 2];
    while (!L.quit) {
        L.cb(L.user, buf, PERIOD_FRAMES);
        const int16_t *p = buf;
        snd_pcm_uframes_t left = PERIOD_FRAMES;
        while (left > 0 && !L.quit) {
            snd_pcm_sframes_t r = snd_pcm_writei(L.pcm, p, left);
            if (r == -EAGAIN) continue;
            if (r < 0) {
                if (snd_pcm_recover(L.pcm, (int)r, 1) < 0) {
                    struct timespec ts = {0, 20 * 1000000L};
                    nanosleep(&ts, NULL);
                    break;
                }
                continue;
            }
            p += r * 2;
            left -= (snd_pcm_uframes_t)r;
        }
    }
    return NULL;
}

int audio_device_open(int rate, AudioMixCallback cb, void *user) {
    if (L.open) return 1;
    memset(&L, 0, sizeof L);
    if (snd_pcm_open(&L.pcm, "default", SND_PCM_STREAM_PLAYBACK, 0) < 0) { L.pcm = NULL; return 0; }
    if (snd_pcm_set_params(L.pcm, SND_PCM_FORMAT_S16_LE, SND_PCM_ACCESS_RW_INTERLEAVED, 2, (unsigned)rate, 1, 60000) < 0) {
        snd_pcm_close(L.pcm);
        L.pcm = NULL;
        return 0;
    }
    L.cb = cb;
    L.user = user;
    L.open = 1;
    if (pthread_create(&L.thread, NULL, alsa_thread, NULL) != 0) {
        snd_pcm_close(L.pcm);
        memset(&L, 0, sizeof L);
        return 0;
    }
    L.thread_started = 1;
    return 1;
}

void audio_device_close(void) {
    if (!L.open) return;
    L.quit = 1;
    if (L.thread_started) pthread_join(L.thread, NULL);
    snd_pcm_drop(L.pcm);
    snd_pcm_close(L.pcm);
    memset(&L, 0, sizeof L);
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
typedef int audio_alsa_unused;
#endif /* !_WIN32 */
