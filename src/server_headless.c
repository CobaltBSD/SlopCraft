/* server_headless.c - the stand-ins build/slopcraft-server links instead of an audio backend.
 *
 * The dedicated server links the same world, block, item, entity and command code the client does, and that code
 * reaches the speakers through audio.h (sound.c) exactly as it reaches the screen through platform.h and GL.  The
 * window and the GL 1.1 are already covered by src/platform_headless.c and src/gl_null.c - the front end
 * "make headless" uses, which import nothing from a window system - so all that is left here is audio.h, and the
 * point of the file is what it does *not* do: no waveOut, no ALSA, no sndio, so build/slopcraft-server imports
 * no winmm, no libasound and no libsndio.  Check it with
 *
 *     llvm-readobj --coff-imports build/slopcraft-server.exe      (Windows)
 *     ldd build/slopcraft-server                                  (Unix)
 *
 * which is also what "make server-check" runs.
 *
 * audio_device_open returns 0, which sound.c reads as "no output device", so nothing is ever mixed; the server
 * never calls sound_init at all, and the sound events blocks and mobs raise go to the connected players as
 * SPacketSoundEffect from the world, not through this file.  The mutex and thread helpers are real - they are
 * the ones net_socket.c already implements for the connector thread - so nothing here is a trap if some future
 * server-side code does start a helper thread through audio.h.
 *
 * Only in the dedicated server build (-DSC_SERVER); the client's builds link their platform's real backend. */
#ifdef SC_SERVER

#include "audio.h"
#include "net.h"
#include <stdio.h>

int audio_device_open(int rate, AudioMixCallback cb, void *user) {
    (void)rate; (void)cb; (void)user;
    return 0;                       /* "no device available": sound.c starts nothing */
}

void audio_device_close(void) {}

struct AudioMutex { NetMutex *m; };

AudioMutex *audio_mutex_create(void) {
    static AudioMutex pool[8];      /* sound.c makes two; a fixed pool avoids a malloc wrapper for nothing */
    static int used;
    if (used >= (int)(sizeof pool / sizeof pool[0])) return NULL;
    AudioMutex *a = &pool[used++];
    a->m = net_mutex_new();
    return a;
}
void audio_mutex_destroy(AudioMutex *m) { if (m && m->m) { net_mutex_free(m->m); m->m = NULL; } }
void audio_mutex_lock(AudioMutex *m) { if (m && m->m) net_mutex_lock(m->m); }
void audio_mutex_unlock(AudioMutex *m) { if (m && m->m) net_mutex_unlock(m->m); }

struct AudioThread { NetThread *t; };

AudioThread *audio_thread_start(void (*fn)(void *arg), void *arg) {
    static AudioThread pool[4];
    static int used;
    if (used >= (int)(sizeof pool / sizeof pool[0])) return NULL;
    AudioThread *t = &pool[used++];
    t->t = net_thread_start(fn, arg);
    return t->t ? t : NULL;
}
void audio_thread_join(AudioThread *t) { if (t && t->t) { net_thread_join(t->t); t->t = NULL; } }

void audio_sleep_ms(int ms) { net_sleep_ms(ms); }
double audio_time_seconds(void) { return net_time(); }

#else
typedef int sc_server_headless_not_in_this_build;
#endif
