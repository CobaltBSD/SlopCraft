/* audio_thread.inc - audio.h's threading helpers (AudioMutex, AudioThread, audio_sleep_ms, audio_time_seconds) over
 * sc_thread.h, written once.
 *
 * Every build links exactly one audio backend - audio_win32.c, audio_alsa.c, audio_sndio.c, or server_headless.c in
 * the dedicated server - and audio.h's helpers have to be in whichever it is, so each of them includes this file
 * right after audio.h instead of carrying its own copy. It also brings in sc_thread.h for the backend's own output
 * thread. */
#include "sc_thread.h"

struct AudioMutex { ScMutex m; };

AudioMutex *audio_mutex_create(void) {
    AudioMutex *m = malloc(sizeof *m);
    if (m) sc_mutex_init(&m->m);
    return m;
}
void audio_mutex_destroy(AudioMutex *m) { if (m) { sc_mutex_free(&m->m); free(m); } }
void audio_mutex_lock(AudioMutex *m) { sc_mutex_lock(&m->m); }
void audio_mutex_unlock(AudioMutex *m) { sc_mutex_unlock(&m->m); }

struct AudioThread { ScThread t; };

AudioThread *audio_thread_start(void (*fn)(void *arg), void *arg) {
    AudioThread *t = malloc(sizeof *t);
    if (!t) return NULL;
    if (!sc_thread_start(&t->t, fn, arg)) { free(t); return NULL; }
    return t;
}

void audio_thread_join(AudioThread *t) {
    if (!t) return;
    sc_thread_join(&t->t);
    free(t);
}

void audio_sleep_ms(int ms) { sc_sleep_ms(ms); }

double audio_time_seconds(void) { return sc_mono_time(); }
