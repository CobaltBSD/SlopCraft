/* test_sound_play.c - plays a few sounds through the full sound.c pipeline (sounds.json lookup, loader
 * thread, mixer, positional panning, a streamed music track).
 * With an output device the sounds are audible; without one the device path is checked to be a no-op and the
 * same sequence is rendered through the offline mixer, checked (non-silent, panning direction, distance
 * attenuation) and written to build/test_sound_play.wav.
 * usage: test_sound_play [root] [--offline]
 * --offline skips the output device entirely, so nothing is audible and the run is unattended-safe; it takes the
 * same path as a machine with no sound card, which checks strictly more (the mixed samples, not only that the
 * device calls are harmless). Without it the sounds come out of the speakers, which is the point of running it by
 * hand.
 * Build (Git Bash, project root, Windows):
 *   clang -std=c99 -Wall -Wextra -Wno-unused-parameter -O2 -Isrc -o build/test_sound_play.exe tests/test_sound_play.c \
 *     src/sound.c src/vorbis.c src/audio_win32.c src/options.c src/assets.c src/util.c src/zip.c src/compress.c \
 *     src/json.c src/png.c src/nbt.c src/ultrafps.c src/memprofile.c src/mathx.c -Itools/deps/include -lwinmm \
 *     -Ltools/deps/lib -lvorbisfile -lvorbis -logg -lpng -lz \
 *     && ./build/test_sound_play.exe . --offline
 * (Linux: replace audio_win32.c with audio_alsa.c and -lwinmm with -lasound -lpthread -lm) */
#include "../src/sound.h"
#include "../src/audio.h"
#include "../src/assets.h"
#include "../src/options.h"
#include "../src/events.h"
#include "../src/entity.h"
#include "../src/util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int offline;
static int16_t *rec;
static size_t rec_frames, rec_cap;
static int fails;

static void expect(int cond, const char *what) {
    printf("%s %s\n", cond ? "ok  " : "FAIL", what);
    if (!cond) fails++;
}

/* The loader thread opens streams and decodes ogg files on the real clock, not the simulated one, so what it has
 * finished by the time a block is mixed would otherwise come down to thread scheduling: a streamed track (music)
 * mixes as silence until it is open. Waiting for it keeps the offline mix the same from run to run. */
static void wait_for_loader(void) {
    static int gave_up;
    if (gave_up) return;
    double t0 = audio_time_seconds();
    while (sound_loader_pending()) {
        if (audio_time_seconds() - t0 > 20.0) { gave_up = 1; expect(0, "loader thread settled within 20s"); return; }
        audio_sleep_ms(1);
    }
}

/* runs the game loop for `seconds`; returns left/right energy mixed during that time (offline only) */
static void pump(Entity *listener, double seconds, double *el, double *er) {
    double l = 0, r = 0;
    if (!offline) {
        double end = audio_time_seconds() + seconds, next_tick = audio_time_seconds();
        while (audio_time_seconds() < end) {
            sound_update(listener, 1.0f);
            if (audio_time_seconds() >= next_tick) { sound_tick(listener); next_tick += 0.05; }   /* 20 client ticks / s */
            audio_sleep_ms(10);
        }
    } else {
        int total = (int)(seconds * AUDIO_RATE);
        for (int done = 0; done < total; done += 441) {
            wait_for_loader();
            sound_update(listener, 1.0f);
            if (done % (441 * 5) == 0) sound_tick(listener);   /* one client tick per 50 ms of audio */
            if (rec_frames + 441 > rec_cap) { rec_cap = rec_cap * 2 + 44100; rec = realloc(rec, rec_cap * 4); }
            int16_t *o = rec + rec_frames * 2;
            sound_mix_offline(o, 441);
            for (int i = 0; i < 441; i++) { l += (double)o[i * 2] * o[i * 2]; r += (double)o[i * 2 + 1] * o[i * 2 + 1]; }
            rec_frames += 441;
        }
    }
    if (el) *el = l;
    if (er) *er = r;
}

int main(int argc, char **argv) {
    const char *root = ".";
    /* --offline never opens the output device, so the test is silent and can run unattended on a machine someone is
     * using; it then takes the same path as a machine with no sound card, which checks strictly more (the mixed
     * samples themselves, not just that the calls do not crash). */
    int force_offline = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--offline")) force_offline = 1;
        else root = argv[i];
    }
    assets_init(root);
    options_defaults(&g_options);
    for (int i = 0; i < SC_COUNT; i++) g_options.sound_volume[i] = 1.0f;

    int ok = force_offline ? 0 : sound_init(root);
    printf("sound_init -> %d, device available=%d\n", ok, sound_available());
    if (!sound_available()) {
        if (!force_offline) {
            /* no device: every call must be a harmless no-op */
            sound_play_at("ui.button.click", SC_MASTER, 0, 0, 0, 1, 1);
            expect(sound_play_ex("block.stone.break", SC_BLOCKS, 0, 0, 0, 1, 1, 1) == 0, "no-device play is a no-op");
            sound_update(NULL, 0);
            sound_stop_all();
            sound_shutdown();
        }
        printf("no audio device (or --offline): rendering through the offline mixer instead\n");
        offline = 1;
        if (!sound_init_offline()) { printf("FAIL offline init\n"); return 1; }
    }

    double el, er;
    uint32_t h = sound_play_ex("ui.button.click", SC_MASTER, 0, 0, 0, 1.0f, 1.0f, 0);
    expect(h != 0, "ui.button.click started");
    pump(NULL, 1.0, &el, &er);
    if (offline) expect(el > 1e6 && er > 1e6, "click audible");
    expect(!sound_is_playing(h), "click finished within 1s");

    /* listener at the origin facing +Z (yaw 0): +X is on the listener's LEFT in Minecraft */
    static Entity listener;
    memset(&listener, 0, sizeof listener);
    listener.eyeHeight = 1.62f;
    static const float xs[3] = {6.0f, -6.0f, 30.0f};
    double energy[3][2];
    for (int i = 0; i < 3; i++) {
        sound_update(&listener, 1.0f);
        h = sound_play_ex("block.stone.break", SC_BLOCKS, xs[i], 1.62f, 0.0f, 1.0f, 0.8f, 1);
        if (i < 2) expect(h != 0, "block.stone.break started");
        pump(&listener, 1.0, &energy[i][0], &energy[i][1]);
    }
    if (offline) {
        printf("     energies L/R: x=+6 %.3g/%.3g  x=-6 %.3g/%.3g  x=30 %.3g/%.3g\n", energy[0][0], energy[0][1],
               energy[1][0], energy[1][1], energy[2][0], energy[2][1]);
        expect(energy[0][0] > energy[0][1] * 4, "sound at +X pans left");
        expect(energy[1][1] > energy[1][0] * 4, "sound at -X pans right");
        expect(energy[2][0] + energy[2][1] < 1.0, "sound beyond 16 blocks is silent");
    }
    sound_play_at("no.such.event", SC_BLOCKS, 0, 0, 0, 1, 1);      /* warns once, no crash */

    /* streamed music (opened by the loader thread, decoded incrementally in the mixer) */
    h = sound_play_ex("music.menu", SC_MUSIC, 0, 0, 0, 1.0f, 1.0f, 0);
    pump(NULL, 2.0, &el, &er);
    expect(h != 0 && sound_is_playing(h), "streamed music.menu playing");
    if (offline) expect(el + er > 1e7, "music audible");
    sound_stop_all();
    expect(!sound_is_playing(h), "stop_all stops music");

    /* category volume 0 -> skipped, like SoundManager.playSound */
    g_options.sound_volume[SC_HOSTILE] = 0;
    expect(sound_play_ex("entity.zombie.ambient", SC_HOSTILE, 0, 0, 0, 1, 1, 1) == 0, "zero category volume skips sound");
    g_options.sound_volume[SC_HOSTILE] = 1;

    /* many overlapping sounds (more than 247 channels) with extreme pitches */
    for (int i = 0; i < 300; i++)
        sound_play_at("block.stone.hit", SC_BLOCKS, (float)(i % 17) - 8, 0, (float)(i % 5), 0.3f, 0.3f + (float)(i % 10) * 0.25f);
    pump(&listener, 0.5, NULL, NULL);

    /* MusicTicker: menu music starts once the initial 100 tick delay has run out, and not before. The delay
     * MusicTicker picks between two tracks is random (vanilla: 20..600 ticks for menu music, and a track that
     * stopped while the music type was something else rerolls it against that type's much longer range), so the
     * offline check restarts the engine and watches the fixed initial delay instead of that random one. */
    if (offline) {
        sound_shutdown();
        if (!sound_init_offline()) { printf("FAIL offline re-init\n"); return 1; }
        pump(NULL, 5.0, &el, &er);                 /* exactly the 100 ticks of the delay: nothing plays yet */
        expect(el + er < 1.0, "MusicTicker silent through its initial 100 tick delay");
        pump(NULL, 3.0, &el, &er);                 /* the 101st tick starts music.menu */
        expect(el + er > 1e7, "MusicTicker started menu music");
    } else pump(NULL, 6.0, NULL, NULL);

    sound_shutdown();
    if (offline && rec) {
        FILE *f = fopen("build/test_sound_play.wav", "wb");
        if (f) {
            uint32_t dl = (uint32_t)(rec_frames * 4), v;
            uint16_t s;
            fwrite("RIFF", 1, 4, f); v = 36 + dl; fwrite(&v, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f);
            v = 16; fwrite(&v, 4, 1, f); s = 1; fwrite(&s, 2, 1, f); s = 2; fwrite(&s, 2, 1, f);
            v = AUDIO_RATE; fwrite(&v, 4, 1, f); v = AUDIO_RATE * 4; fwrite(&v, 4, 1, f);
            s = 4; fwrite(&s, 2, 1, f); s = 16; fwrite(&s, 2, 1, f);
            fwrite("data", 1, 4, f); fwrite(&dl, 4, 1, f); fwrite(rec, 4, rec_frames, f);
            fclose(f);
            printf("wrote build/test_sound_play.wav (%.1fs)\n", (double)rec_frames / AUDIO_RATE);
        }
        free(rec);
    }
    printf("test_sound_play: %s\n", fails ? "FAILURES" : "all passed");
    return fails ? 1 : 0;
}
