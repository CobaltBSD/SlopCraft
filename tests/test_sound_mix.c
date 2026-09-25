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
 *     src/json.c src/png.c src/nbt.c -Itools/deps/include -lwinmm \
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

    /* 6c. pauseAllSounds holds a sound in place; resumeAllSounds continues it from the start of the source */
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

    sound_shutdown();
    free(src);
    printf("test_sound_mix: %d/%d checks passed%s\n", checks - fails, checks, rate_ok ? "" : " (source not 44.1 kHz: exact checks skipped)");
    return fails ? 1 : 0;
}
