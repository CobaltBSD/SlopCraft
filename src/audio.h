/* audio.h - audio output backend (waveOut on Windows: audio_win32.c, sndio on OpenBSD: audio_sndio.c, ALSA
 * elsewhere: audio_alsa.c, none in the dedicated server: server_headless.c) plus the small threading helpers
 * sound.c needs, and a few extra sound.c controls not in sound.h. The helpers are sc_thread.h's, written once in
 * audio_thread.inc, which every backend includes.
 *
 * Link flags: Windows  -lwinmm
 *             Linux    -lasound -lpthread */
#ifndef SC_AUDIO_H
#define SC_AUDIO_H

#include <stddef.h>     /* size_t: <stdint.h> does not define it (mingw's happens to; OpenBSD's does not) */
#include <stdint.h>

#define AUDIO_RATE 44100

/* Called from the backend's output thread: fill `frames` interleaved stereo s16 frames. */
typedef void (*AudioMixCallback)(void *user, int16_t *out, int frames);

/* Opens the default output device (stereo s16) and starts pulling audio. Returns 1 on success, 0 if no
 * device is available (nothing is started then). The backend logs the device names it found.
 *
 * On output latency: sound.c puts a newly played sound into the mix within about 1 ms once its ogg is decoded, and
 * about 13 ms the first time (the loader thread decodes it), measured through sound_mix_offline. The backend adds
 * its ring, 93 ms on Windows. Anything beyond that is below us - notably a remote desktop session, where the only
 * device is "Remote Audio" and the redirection to the client buffers far more than this does. Shrinking the ring
 * does not help there and costs audible breakup, so don't. */
int  audio_device_open(int rate, AudioMixCallback cb, void *user);
/* Stops the output thread (the callback is never invoked after this returns) and closes the device. */
void audio_device_close(void);

typedef struct AudioMutex AudioMutex;
AudioMutex *audio_mutex_create(void);
void audio_mutex_destroy(AudioMutex *m);
void audio_mutex_lock(AudioMutex *m);
void audio_mutex_unlock(AudioMutex *m);

typedef struct AudioThread AudioThread;
AudioThread *audio_thread_start(void (*fn)(void *arg), void *arg);
void audio_thread_join(AudioThread *t);   /* waits and frees */

void   audio_sleep_ms(int ms);
double audio_time_seconds(void);          /* monotonic */

/* ---- extra sound.c API (sound.h is the main interface) ---- */

/* sound_play_at with explicit attenuation: attenuate=0 is AttenuationType.NONE (UI / music), 1 LINEAR.
 * Returns a handle (0 if nothing was started). */
uint32_t sound_play_ex(const char *event, int category, float x, float y, float z, float volume, float pitch, int attenuate);
/* the same for a sound with repeat = true and repeatDelay = 0 (paulscode's looping source): the picked file loops
 * seamlessly on its channel until the handle is stopped */
uint32_t sound_play_loop(const char *event, int category, float x, float y, float z, float volume, float pitch, int attenuate);
void sound_stop_handle(uint32_t handle);
/* SoundEventAccessor.cloneEntry: one of an event's sounds ("ic2:machines/x"), its volume, pitch, streaming */
int sound_pick_file(const char *event, char *out, size_t n, float *volume, float *pitch, int *stream);
/* a sound file with no sounds.json event (ns, "sounds/x.ogg"): a mod driving paulscode itself; 0 when not started */
uint32_t sound_play_file(const char *ns, const char *path, int category, float x, float y, float z, float volume,
                         float pitch, int attenuate, int loop);
/* paulscode's setPosition / setVolume / setPitch on a playing source (volume and pitch before the sounds.json factors) */
void sound_update_handle(uint32_t handle, float x, float y, float z, float volume, float pitch);
/* ITickableSound (MovingSound): SoundManager.playSound starts it from `init`, the ISound fields its constructor set,
 * and every SoundManager.updateAllSounds (sound_tick) then calls `tick` with a copy of `ctx` and the fields to
 * change; tick returns ISound.isDonePlaying. It stops being called once the sound is stopped and removed. tick runs
 * with the sound engine's lock held and must not call any sound_* function. Returns 0 when playSound skipped it. */
typedef struct { float x, y, z, volume, pitch; } SoundTickState;
typedef int (*SoundTickFn)(void *ctx, SoundTickState *st);
#define SOUND_TICK_CTX 32
uint32_t sound_play_tickable(const char *event, int category, int attenuate, const SoundTickState *init,
                             SoundTickFn tick, const void *ctx, size_t ctx_size);
/* SoundManager.isSoundPlaying (MusicTicker): playing, or stopped but not yet removed at least 20 ticks after start */
int  sound_manager_is_playing(uint32_t handle);
/* SoundManager.pauseAllSounds / resumeAllSounds (singleplayer pause menu) */
void sound_pause_all(void);
void sound_resume_all(void);
/* SoundManager.playDelayedSound: starts the sound `ticks` client ticks from now */
void sound_play_delayed(const char *event, int category, float x, float y, float z, float volume, float pitch, int ticks);
int  sound_is_playing(uint32_t handle);
/* the ISoundEventListeners (subtitles) told of a known event played some other way (the Forge layer's SoundManager) */
void sound_notify_listeners(const char *event, float x, float y, float z, float volume, int attenuate);
/* SoundManager.stop(name, category): event "" = all; category < 0 = any category */
void sound_stop(const char *event, int category);
/* Minecraft.getAmbientMusicType inputs the listener entity can't provide: GuiWinGame open, dragon fight */
void sound_set_music_context(int credits_screen, int end_boss);
/* GuiBossOverlay.shouldPlayEndBossMusic: a boss bar with the "play end boss music" flag is shown */
void sound_set_end_boss_music(int on);
/* 1 when an output device is open and sounds.json was loaded */
int  sound_available(void);
/* Initialises everything except the output device (tests / headless capture); audio is then produced only
 * by calling sound_mix_offline, which runs the same mixer the device thread would. Use sound_shutdown. */
int  sound_init_offline(void);
void sound_mix_offline(int16_t *out, int frames);
/* How many playing channels are still waiting on the loader thread: a stream it has not opened yet, or a sound
 * whose ogg is still queued for decoding. Those channels mix as silence until it is done, and it works on the real
 * clock, so an offline capture that wants the same samples on every run pumps this to zero before it mixes. */
int  sound_loader_pending(void);
/* the decoded sounds' bytes; the plays of a non-streamed sound so far and how many of them found it not yet decoded
 * (a first play, which waits for the loader); the loader's decodes and their wall time (the mem script op) */
void sound_cache_stats(long long *bytes, int *plays, int *cold_plays, int *decodes, double *decode_seconds);
/* the high memory profile's decode-ahead runs only on ticks the game says are idle (no section build waiting): the
 * meshes of the view and of the turns come first. Game thread, before sound_tick. */
void sound_decode_ahead_allow(int allowed);

#endif
