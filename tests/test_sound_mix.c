/* test_sound_mix.c - deterministic checks of the sound.c mixer through sound_init_offline / sound_mix_offline,
 * compared sample by sample against the decoded source and the gains vanilla's SoundManager + paulscode LINEAR
 * attenuation would give (worked out by hand below):
 *   gain = clamp(volume * categoryVolume, 0, 1) * masterVolume * max(0, 1 - distance / (16 * max(1, volume)))
 *   (paulscode computes the LINEAR gain itself, so stereo sources such as the click are attenuated too, just not panned)
 *   pitch = clamp(pitch, 0.5, 2)   (playback rate multiplier)
 * The sound used is ui.button.click (one file, sounds/random/click.ogg), so no random variant choice is involved.
 *
 * Build (Git Bash, project root, Windows):
 *   clang -std=c99 -Wall -Wextra -Wno-unused-parameter -O2 -Isrc -o build/test_sound_mix.exe tests/test_sound_mix.c \
 *     src/sound.c src/vorbis.c src/audio_win32.c src/options.c src/assets.c src/util.c src/zip.c src/compress.c \
 *     src/json.c src/png.c src/nbt.c src/ultrafps.c src/memprofile.c src/mathx.c src/cpu.c src/simd.c \
 *     -Itools/deps/include -lwinmm \
 *     -Ltools/deps/lib -lvorbisfile -lvorbis -logg -lpng -lz
 * usage: test_sound_mix [root]   (root holds assets/ like the game) */
#include "../src/sound.h"
#include "../src/audio.h"
#include "../src/assets.h"
#include "../src/options.h"
#include "../src/events.h"
#include "../src/entity.h"
#include "../src/vorbis.h"
#include "../src/util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

static int fails, checks;
static void expect(int cond, const char *what) {
    checks++;
    printf("%s %s\n", cond ? "ok  " : "FAIL", what);
    if (!cond) fails++;
}

static int16_t *src;          /* decoded click, interleaved */
static int src_ch, src_rate;
static int64_t src_frames;

#define OUT_FRAMES 44100
static int16_t out[OUT_FRAMES * 2];

/* plays and mixes one second; the loader thread decodes asynchronously, and a channel whose data is not ready yet
 * neither advances nor outputs, so waiting before the first mix keeps the output aligned with the source */
static void run(uint32_t h) {
    (void)h;
    audio_sleep_ms(400);
    memset(out, 0, sizeof out);
    for (int done = 0; done < OUT_FRAMES; done += 441) sound_mix_offline(out + done * 2, 441);
}

/* expected output sample for source frame f (mono or the left channel) at gain g and integer step */
static int expect_sample(int64_t f, int chan, float g) {
    if (f >= src_frames) return 0;
    int16_t s = src[f * src_ch + (src_ch == 2 ? chan : 0)];
    float v = (float)s * (1.0f / 32768.0f) * g * 32767.0f;
    return (int)lrintf(v);
}

/* max |out - expected| over the first n frames, for output step `step` source frames per output frame */
static int max_err(float gl, float gr, int step, int n) {
    int worst = 0;
    for (int i = 0; i < n; i++) {
        int el = expect_sample((int64_t)i * step, 0, gl), er = expect_sample((int64_t)i * step, 1, gr);
        int dl = abs(out[i * 2] - el), dr = abs(out[i * 2 + 1] - er);
        if (dl > worst) worst = dl;
        if (dr > worst) worst = dr;
    }
    return worst;
}

static double energy(int from, int to) {
    double e = 0;
    for (int i = from; i < to; i++) e += (double)out[i * 2] * out[i * 2] + (double)out[i * 2 + 1] * out[i * 2 + 1];
    return e;
}

/* ---- OpenAL Soft's panning of a mono source, SoundManager's playingSounds and the ITickableSound life cycle ---- */

static int calls, done_after;
static int count_tick(void *ctx, SoundTickState *st) {
    (void)ctx;
    calls++;
    st->volume = 1.0f;
    return done_after > 0 && calls >= done_after;
}

/* the mono random/orb (entity.experience_orb.pickup) mixed at gains gl / gr: OpenAL Soft 1.15's sqrt(1 - a), sqrt(a)
 * between speakers at -90 and +90 degrees, plus the ambient gain sqrt(1/2) * (1 - DirGain), worked out by hand */
static int mono_err(uint32_t h, float gl, float gr) {
    run(h);
    int n = src_frames < 4000 ? (int)src_frames : 4000;
    return max_err(gl, gr, 1, n);
}

static void place(float x, float y, float z, float yaw, float pitch) {
    Entity l;
    memset(&l, 0, sizeof l);
    l.posX = l.prevPosX = x; l.posY = l.prevPosY = y; l.posZ = l.prevPosZ = z;
    l.rotationYaw = l.prevRotationYaw = yaw;
    l.rotationPitch = l.prevRotationPitch = pitch;
    sound_update(&l, 1.0f);
}

static void more_checks(void) {
    size_t len;
    uint8_t *data = assets_load("minecraft", "sounds/random/orb.ogg", &len);
    int16_t *click = src;
    int click_ch = src_ch, click_rate = src_rate;
    int64_t click_frames = src_frames;
    src = data ? vorbis_decode_s16(data, len, &src_ch, &src_rate, &src_frames) : NULL;
    free(data);
    expect(src && src_ch == 1, "random/orb decodes as mono");
    if (src && src_ch == 1 && src_rate == AUDIO_RATE) {
        const float s = 0.70710678f;   /* sqrt(1/2) */
        /* listener at the origin facing +Z (yaw 0, pitch 0): its right hand points to -X */
        place(0, 0, 0, 0, 0);
        uint32_t h = sound_play_ex("entity.experience_orb.pickup", SC_BLOCKS, -4.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1);
        expect(mono_err(h, 0.0f, 0.75f) <= 1, "pan: 4 blocks to the right -> left 0, right 1 - 4/16");
        h = sound_play_ex("entity.experience_orb.pickup", SC_BLOCKS, 0.0f, 0.0f, 8.0f, 1.0f, 1.0f, 1);
        expect(mono_err(h, 0.5f * s, 0.5f * s) <= 1, "pan: 8 blocks ahead -> 0.5 * sqrt(1/2) on both");
        h = sound_play_ex("entity.experience_orb.pickup", SC_BLOCKS, 0.0f, 0.0f, -8.0f, 1.0f, 1.0f, 1);
        expect(mono_err(h, 0.5f * s, 0.5f * s) <= 1, "pan: 8 blocks behind -> the same as ahead");
        /* up and to the right: distance 4 sqrt 2, DirGain sqrt(1/2) at +90 degrees, the rest ambient */
        float g = 1.0f - 5.656854f / 16.0f;
        h = sound_play_ex("entity.experience_orb.pickup", SC_BLOCKS, -4.0f, 4.0f, 0.0f, 1.0f, 1.0f, 1);
        expect(mono_err(h, g * s * (1.0f - s), g * s) <= 1, "pan: above and to the right -> the vertical part on both");
        /* ahead and to the right: 45 degrees, a = 0.75 */
        h = sound_play_ex("entity.experience_orb.pickup", SC_BLOCKS, -4.0f, 0.0f, 4.0f, 1.0f, 1.0f, 1);
        expect(mono_err(h, g * 0.5f, g * 0.8660254f) <= 1, "pan: 45 degrees right -> sqrt(1/4), sqrt(3/4)");
        /* the same source with the listener looking straight down: it is now below and to the right */
        place(0, 0, 0, 0, 90);
        h = sound_play_ex("entity.experience_orb.pickup", SC_BLOCKS, -4.0f, 0.0f, 4.0f, 1.0f, 1.0f, 1);
        expect(mono_err(h, g * s * (1.0f - s), g * s) <= 1, "pan: the pitch turns the listener (looking down)");
        /* AttenuationType.NONE is not attenuated but still placed: a UI sound at (0, 0, 0) with the listener 100
         * blocks east of it, facing south, comes from the right only */
        place(100, 0, 0, 0, 0);
        h = sound_play_ex("entity.experience_orb.pickup", SC_MASTER, 0, 0, 0, 1.0f, 1.0f, 0);
        expect(mono_err(h, 0.0f, 1.0f) <= 1, "pan: an unattenuated sound leans towards its position");
        /* sound_update without a listener keeps the last one (SoundManager.setListener ignores a null player) */
        sound_update(NULL, 1.0f);
        h = sound_play_ex("entity.experience_orb.pickup", SC_MASTER, 0, 0, 0, 1.0f, 1.0f, 0);
        expect(mono_err(h, 0.0f, 1.0f) <= 1, "pan: the listener stays where it was last set");
        place(0, 0, 0, 0, 0);
    }
    free(src);
    src = click; src_ch = click_ch; src_rate = click_rate; src_frames = click_frames;

    /* 14. SoundManager.isSoundPlaying: true while playing; a sound that ends in its first 20 ticks is not playing at
     *     once; one stopped after that stays "playing" until the next updateAllSounds removes it */
    sound_stop_all();
    uint32_t h = sound_play_ex("ui.button.click", SC_MASTER, 0, 0, 0, 1.0f, 1.0f, 0);
    expect(sound_manager_is_playing(h), "isSoundPlaying: a new sound is playing");
    run(h);
    expect(!sound_manager_is_playing(h), "isSoundPlaying: ended within 20 ticks -> false");
    h = sound_play_loop("ui.button.click", SC_MASTER, 0, 0, 0, 1.0f, 1.0f, 0);
    for (int i = 0; i < 20; i++) sound_tick(NULL);
    sound_stop_handle(h);
    expect(sound_manager_is_playing(h), "isSoundPlaying: stopped at 20 ticks -> still true before the next tick");
    sound_tick(NULL);
    expect(!sound_manager_is_playing(h), "isSoundPlaying: removed by updateAllSounds -> false");

    /* 15. ITickableSound: skipped at volume 0 and never updated; otherwise update() runs once per tick, a done sound
     *     is stopped but updated until it is removed 20 ticks after its start, then never again */
    SoundTickState st = {0, 0, 0, 0.0f, 1.0f};
    calls = 0; done_after = 0;
    expect(sound_play_tickable("ui.button.click", SC_NEUTRAL, 1, &st, count_tick, NULL, 0) == 0, "tickable at volume 0 is skipped");
    sound_tick(NULL);
    expect(calls == 0, "a skipped tickable is never updated");
    st.volume = 1.0f;
    calls = 0; done_after = 3;
    h = sound_play_tickable("ui.button.click", SC_NEUTRAL, 1, &st, count_tick, NULL, 0);
    for (int i = 0; i < 3; i++) sound_tick(NULL);
    expect(calls == 3 && !sound_is_playing(h), "tickable done after 3 updates: its source is stopped");
    for (int i = 0; i < 30; i++) sound_tick(NULL);
    expect(calls == 20, "a done tickable is updated until its entry goes, 20 ticks after it started");

    /* 16. a slider move stops every sound of that category whose clamped volume is 0 (SoundManager.setVolume) */
    calls = 0; done_after = 0;
    st.volume = 1.0f;
    h = sound_play_loop("ui.button.click", SC_NEUTRAL, 0, 0, 0, 1.0f, 1.0f, 0);
    sound_update_handle(h, 0, 0, 0, 0.0f, 1.0f);
    g_options.sound_volume[SC_NEUTRAL] = 0.8f;
    sound_update(NULL, 1.0f);
    expect(!sound_is_playing(h), "a silent sound is stopped when its category's level changes");
    g_options.sound_volume[SC_NEUTRAL] = 1.0f;
    sound_update(NULL, 1.0f);

    /* 17. resumeAllSounds plays every source still in playingSounds: one that already ended is heard again */
    sound_stop_all();
    h = sound_play_ex("ui.button.click", SC_MASTER, 0, 0, 0, 1.0f, 1.0f, 0);
    run(h);
    sound_pause_all();
    sound_resume_all();
    run(h);
    if (src_rate == AUDIO_RATE) expect(max_err(1.0f, 1.0f, 1, 4000) <= 1, "a finished sound not yet removed replays on resume");
    sound_tick(NULL);

    /* 18. stopAllSounds also forgets the delayed sounds */
    sound_play_delayed("ui.button.click", SC_MASTER, 0, 0, 0, 1.0f, 1.0f, 1);
    sound_stop_all();
    sound_tick(NULL);
    run(0);
    expect(energy(0, OUT_FRAMES) == 0.0, "stopAllSounds drops the delayed sounds");
}

int main(int argc, char **argv) {
    const char *root = argc > 1 ? argv[1] : ".";
    assets_init(root);
    options_defaults(&g_options);
    for (int i = 0; i < SC_COUNT; i++) g_options.sound_volume[i] = 1.0f;
    g_options.sound_volume[SC_MUSIC] = 0.0f;          /* keep the MusicTicker out of the measurements */

    size_t len;
    uint8_t *data = assets_load("minecraft", "sounds/random/click.ogg", &len);
    if (!data) { printf("FAIL cannot load sounds/random/click.ogg (run from the project root)\n"); return 1; }
    src = vorbis_decode_s16(data, len, &src_ch, &src_rate, &src_frames);
    free(data);
    expect(src && src_frames > 1000, "click decodes");
    printf("     click: %d ch, %d Hz, %lld frames\n", src_ch, src_rate, (long long)src_frames);
    if (!src) return 1;
    int n = src_frames < 4000 ? (int)src_frames : 4000;
    int rate_ok = src_rate == AUDIO_RATE;             /* sample-exact comparisons need a 1:1 rate */

    if (!sound_init_offline()) { printf("FAIL offline init\n"); return 1; }

    /* 1. non-positional MASTER sound at full volume: the source passed through unchanged (gain 1) */
    uint32_t h = sound_play_ex("ui.button.click", SC_MASTER, 0, 0, 0, 1.0f, 1.0f, 0);
    expect(h != 0, "ui.button.click started");
    run(h);
    if (rate_ok) expect(max_err(1.0f, 1.0f, 1, n) <= 1, "unattenuated output equals the source (+-1 LSB)");
    expect(energy(0, OUT_FRAMES) > 1e6, "click audible");
    expect(!sound_is_playing(h), "click channel released after it ended");

    /* 2. category and master volume multiply: blocks 0.5 * master 0.5 = 0.25 */
    g_options.sound_volume[SC_BLOCKS] = 0.5f;
    g_options.sound_volume[SC_MASTER] = 0.5f;
    h = sound_play_ex("ui.button.click", SC_BLOCKS, 0, 0, 0, 1.0f, 1.0f, 0);
    run(h);
    if (rate_ok) expect(max_err(0.25f, 0.25f, 1, n) <= 1, "blocks 0.5 x master 0.5 -> gain 0.25");
    g_options.sound_volume[SC_BLOCKS] = 1.0f;
    g_options.sound_volume[SC_MASTER] = 1.0f;

    /* 3. volume is clamped to 1 after the category multiply: volume 3 plays at gain 1 */
    h = sound_play_ex("ui.button.click", SC_MASTER, 0, 0, 0, 3.0f, 1.0f, 0);
    run(h);
    if (rate_ok) expect(max_err(1.0f, 1.0f, 1, n) <= 1, "volume 3 clamps to gain 1");

    /* 4. LINEAR attenuation: listener at the origin facing +Z (yaw 0), source 8 blocks straight ahead:
     *    1 - 8/16 = 0.5 on both channels (no pan when centred) */
    Entity listener;
    memset(&listener, 0, sizeof listener);
    sound_update(&listener, 1.0f);
    h = sound_play_ex("ui.button.click", SC_BLOCKS, 0.0f, 0.0f, 8.0f, 1.0f, 1.0f, 1);
    run(h);
    if (rate_ok) expect(max_err(0.5f, 0.5f, 1, n) <= 1, "8 blocks ahead -> gain 0.5");

    /* 5. volume > 1 stretches the attenuation distance to 16 * volume: volume 2 at 16 blocks -> 1 - 16/32 = 0.5,
     *    and the gain itself is clamped to 1 */
    h = sound_play_ex("ui.button.click", SC_BLOCKS, 0.0f, 0.0f, 16.0f, 2.0f, 1.0f, 1);
    run(h);
    if (rate_ok) expect(max_err(0.5f, 0.5f, 1, n) <= 1, "volume 2 at 16 blocks -> gain 0.5");

    /* 6. beyond the attenuation distance the sound is silent */
    h = sound_play_ex("ui.button.click", SC_BLOCKS, 0.0f, 0.0f, 17.0f, 1.0f, 1.0f, 1);
    run(h);
    expect(energy(0, OUT_FRAMES) == 0.0, "17 blocks away is silent");

    /* 6b. ITickableSound: a sound started out of range and moved to 8 blocks by sound_update_handle is heard at 0.5 */
    h = sound_play_ex("ui.button.click", SC_BLOCKS, 0.0f, 0.0f, 17.0f, 1.0f, 1.0f, 1);
    sound_update_handle(h, 0.0f, 0.0f, 8.0f, 1.0f, 1.0f);
    run(h);
    if (rate_ok) expect(max_err(0.5f, 0.5f, 1, n) <= 1, "moved tickable sound: gain follows the new position");

    /* 6c. pauseAllSounds holds a sound in place; resumeAllSounds continues it from the start of the source (the
     *     sounds above are stopped first: resumeAllSounds would play them again, see 17) */
    sound_stop_all();
    h = sound_play_ex("ui.button.click", SC_MASTER, 0, 0, 0, 1.0f, 1.0f, 0);
    audio_sleep_ms(400);
    sound_pause_all();
    memset(out, 0, sizeof out);
    for (int done = 0; done < OUT_FRAMES; done += 441) sound_mix_offline(out + done * 2, 441);
    expect(energy(0, OUT_FRAMES) == 0.0 && sound_is_playing(h), "paused sound is silent but kept");
    sound_resume_all();
    run(h);
    if (rate_ok) expect(max_err(1.0f, 1.0f, 1, n) <= 1, "resumed sound plays from where it was paused");

    /* 7. pitch 2 doubles the playback rate: output frame i is source frame 2i, and the sound lasts half as long */
    h = sound_play_ex("ui.button.click", SC_MASTER, 0, 0, 0, 1.0f, 2.0f, 0);
    run(h);
    if (rate_ok) expect(max_err(1.0f, 1.0f, 2, n / 2) <= 1, "pitch 2 reads every second source frame");
    int last = 0;
    for (int i = 0; i < OUT_FRAMES; i++) if (out[i * 2] || out[i * 2 + 1]) last = i;
    expect(last <= src_frames / 2 + 1, "pitch 2 halves the length");

    /* 8. pitch is clamped to 0.5..2: pitch 4 behaves exactly like pitch 2 */
    h = sound_play_ex("ui.button.click", SC_MASTER, 0, 0, 0, 1.0f, 4.0f, 0);
    run(h);
    if (rate_ok) expect(max_err(1.0f, 1.0f, 2, n / 2) <= 1, "pitch 4 is clamped to 2");

    /* 9. pitch 0.5: linear interpolation halfway between frames: out[2i+1] = (s[i] + s[i+1]) / 2 */
    h = sound_play_ex("ui.button.click", SC_MASTER, 0, 0, 0, 1.0f, 0.5f, 0);
    run(h);
    if (rate_ok) {
        int worst = 0;
        for (int i = 0; i < n / 2 - 1; i++) {
            float s = ((float)src[i * src_ch] + (float)src[(i + 1) * src_ch]) * 0.5f * (1.0f / 32768.0f) * 32767.0f;
            int d = abs(out[(2 * i + 1) * 2] - (int)lrintf(s));
            if (d > worst) worst = d;
        }
        expect(worst <= 1, "pitch 0.5 interpolates linearly between source frames");
    }

    /* 10. a zero category volume skips the sound entirely (SoundManager: "volume was zero") */
    g_options.sound_volume[SC_BLOCKS] = 0.0f;
    expect(sound_play_ex("ui.button.click", SC_BLOCKS, 0, 0, 0, 1.0f, 1.0f, 0) == 0, "zero category volume: not started");
    g_options.sound_volume[SC_BLOCKS] = 1.0f;

    /* 11. unknown events are rejected */
    expect(sound_play_ex("no.such.event", SC_BLOCKS, 0, 0, 0, 1.0f, 1.0f, 0) == 0, "unknown event: not started");

    /* 12. repeat with repeatDelay 0 (paulscode looping source): the same buffer wraps without a gap, so output frame i
     *     is source frame i mod length for the whole second, and the channel is still playing afterwards */
    h = sound_play_loop("ui.button.click", SC_MASTER, 0, 0, 0, 1.0f, 1.0f, 0);
    run(h);
    if (rate_ok && src_frames < OUT_FRAMES) {
        int worst = 0;
        for (int i = 0; i < OUT_FRAMES; i++) {
            int d = abs(out[i * 2] - expect_sample(i % src_frames, 0, 1.0f));
            if (d > worst) worst = d;
        }
        expect(worst <= 1, "looping sound repeats the source seamlessly");
    }
    expect(sound_is_playing(h), "looping sound keeps its channel");
    sound_stop_handle(h);
    expect(!sound_is_playing(h), "looping sound stops when stopped");

    /* 13. SoundManager.playDelayedSound counts client ticks (sound_tick), not mixed audio time */
    sound_play_delayed("ui.button.click", SC_MASTER, 0, 0, 0, 1.0f, 1.0f, 2);
    run(0);
    double before = energy(0, OUT_FRAMES);
    sound_tick(NULL);
    sound_tick(NULL);
    run(0);
    expect(before == 0.0 && energy(0, OUT_FRAMES) > 1e6, "delayed sound starts after two client ticks");

    more_checks();

    sound_shutdown();
    free(src);
    printf("test_sound_mix: %d/%d checks passed%s\n", checks - fails, checks, rate_ok ? "" : " (source not 44.1 kHz: exact checks skipped)");
    return fails ? 1 : 0;
}
