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
 * SPacketSoundEffect from the world, not through this file.  The mutex and thread helpers are real - the same
 * src/audio_thread.inc every backend includes - so nothing here is a trap if some future server-side code does
 * start a helper thread through audio.h.
 *
 * Only in the dedicated server build (-DSC_SERVER); the client's builds link their platform's real backend. */
#ifdef SC_SERVER

#include "audio.h"
#include "audio_thread.inc"

int audio_device_open(int rate, AudioMixCallback cb, void *user) {
    (void)rate; (void)cb; (void)user;
    return 0;                       /* "no device available": sound.c starts nothing */
}

void audio_device_close(void) {}

#else
typedef int sc_server_headless_not_in_this_build;
#endif
