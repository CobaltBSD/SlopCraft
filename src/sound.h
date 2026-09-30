/* sound.h - SoundHandler/SoundManager: sounds.json events, OGG Vorbis decoding, positional mixing, music. */
#ifndef SC_SOUND_H
#define SC_SOUND_H

struct Entity;

int  sound_init(const char *root);
void sound_shutdown(void);
/* event name as in sounds.json ("block.stone.break"); category SC_*; position in world space
 * (ignored for SC_MASTER UI sounds). */
void sound_play_at(const char *event, int category, float x, float y, float z, float volume, float pitch);
/* per frame: listener position/orientation (SoundHandler.setListener) and channel gains */
void sound_update(struct Entity *listener, float partial);
/* per client tick while the game is not paused (Minecraft.runTick): MusicTicker.update and SoundHandler.update
 * (SoundManager.updateAllSounds: playTime, delayed sounds) */
void sound_tick(struct Entity *listener);
void sound_stop_all(void);
void sound_reload(void);   /* resource packs changed: stop everything, re-read sounds.json, drop decoded sounds */
/* SoundEvent.REGISTRY keys ("minecraft:block.stone.break", sounds.json order) for command tab completion */
int  sound_event_names(const char *const **out);
/* ISoundEventListener (SoundManager.addListener / removeListener): called on the game thread for every played sound
 * event that exists in sounds.json, with its "subtitle" translation key (NULL when it has none), position (0,0,0 for
 * non-positional sounds, like vanilla's ISound for UI / music), volume and whether it is positional (attenuated).
 * Used by GuiSubtitleOverlay (gui_subtitle.c). */
typedef void (*SoundPlayListener)(void *ctx, const char *event, const char *subtitle_key, float x, float y, float z,
                                  float volume, int positional);
void sound_add_listener(SoundPlayListener fn, void *ctx);
void sound_remove_listener(SoundPlayListener fn, void *ctx);

/* The mods' side (NULL without them). SoundHandler reads the sounds.json of every resource domain: the domains the
 * mods' assets add (a Forge mod's jar, a Lua mod's folder) are listed by this hook. And Minecraft.getAmbientMusicType
 * asks the client world's WorldProvider.getMusicType first: a mod dimension's own music (Twilight Forest's), its
 * sound event and delays (1), 0 for none, -1 while the client has no world of that dimension. */
extern int (*g_sound_mod_domains_hook)(const char **out, int max);
extern int (*g_sound_mod_music_hook)(int dimension, char *event, int event_size, int *min_delay, int *max_delay);

#endif
