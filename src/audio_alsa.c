/* audio_alsa.c - ALSA output backend for Linux (and other non-Windows systems with ALSA).
 * A thread repeatedly asks the mix callback for a period of audio and writes it with snd_pcm_writei,
 * recovering from underruns. Link with -lasound -lpthread. The threading helpers of audio.h come from
 * audio_thread.inc. */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#include <alsa/asoundlib.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include "audio.h"
#include "audio_thread.inc"

#define PERIOD_FRAMES 512

static struct {
    snd_pcm_t *pcm;
    ScThread thread;
    int thread_started;
    volatile int quit;
    AudioMixCallback cb;
    void *user;
    int open;
} L;

static void alsa_thread(void *arg) {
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
                    sc_sleep_ms(20);
                    break;
                }
                continue;
            }
            p += r * 2;
            left -= (snd_pcm_uframes_t)r;
        }
    }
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
    if (!sc_thread_start(&L.thread, alsa_thread, NULL)) {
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
    if (L.thread_started) sc_thread_join(&L.thread);
    snd_pcm_drop(L.pcm);
    snd_pcm_close(L.pcm);
    memset(&L, 0, sizeof L);
}

#else
typedef int audio_alsa_unused;
#endif /* !_WIN32 */
