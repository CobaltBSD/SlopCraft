/* audio_sndio.c - sndio output backend (OpenBSD, and any system with libsndio).
 * A thread asks the mix callback for a block of audio and writes it with sio_write, reopening the device if it
 * disconnects (sio_eof). Link with -lsndio -lpthread. The threading helpers of audio.h come from
 * audio_thread.inc. */
#ifndef _WIN32
#include <sndio.h>
#include <stdlib.h>
#include <string.h>
#include "audio.h"
#include "audio_thread.inc"

#define PERIOD_FRAMES 512

static struct {
    struct sio_hdl *hdl;
    ScThread thread;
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

static void sndio_thread(void *arg) {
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
                sc_sleep_ms(200);
                if (S.quit || !sndio_configure(S.rate)) return;
                break;
            }
            p += n;
            left -= n;
        }
    }
}

int audio_device_open(int rate, AudioMixCallback cb, void *user) {
    if (S.open) return 1;
    memset(&S, 0, sizeof S);
    S.rate = rate;
    if (!sndio_configure(rate)) return 0;
    S.cb = cb;
    S.user = user;
    S.open = 1;
    if (!sc_thread_start(&S.thread, sndio_thread, NULL)) {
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
    if (S.thread_started) sc_thread_join(&S.thread);
    if (S.hdl) {
        sio_stop(S.hdl);
        sio_close(S.hdl);
    }
    memset(&S, 0, sizeof S);
}

#else
typedef int audio_sndio_unused;
#endif /* !_WIN32 */
