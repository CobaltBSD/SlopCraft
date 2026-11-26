/* test_ultrafps.c - UltraFPS mode (src/ultrafps.c): with the mode off every value the engine reads is vanilla's,
 * whatever the settings say; with it on they follow the settings; the settings file round-trips, and a hand-edited
 * file is clamped to what the settings screen could have produced. Also the memory profile (src/memprofile.c), the
 * other SlopCraft setting on the same screen: balanced answers what the engine did before the profile existed, and
 * the command line's choice outranks the saved one until the screen makes a new one.
 * Usage: test_ultrafps   (needs nothing but a writable build/tmp)
 * Build + run (Git Bash, project root):
 *   export PATH="$PWD/tools/llvm-mingw-20260908-ucrt-x86_64/bin:$PATH"
 *   clang -std=c99 -Wall -Wextra -Wno-unused-parameter -O2 -Isrc tests/test_ultrafps.c src/ultrafps.c src/memprofile.c \
 *     src/util.c -o build/test_ultrafps.exe && ./build/test_ultrafps.exe
 *   (or "sh tests/run.sh ultrafps", which builds it the same way and runs it from the project root) */
#include "../src/ultrafps.h"
#include "../src/memprofile.h"
#include "../src/util.h"
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* settings far from every default, so an accessor that ignored g_ultrafps would show it */
static void extreme_settings(void) {
    ultra_defaults(&g_ultra);
    g_ultra.builder_threads = 2;
    g_ultra.chunk_uploads = 4;
    g_ultra.render_scale = 50;
    g_ultra.frame_cap = 30;
    g_ultra.unfocused_fps = 5;
    g_ultra.entity_distance = 50;
    g_ultra.tile_distance = 16;
    g_ultra.particle_distance = 8;
    g_ultra.particle_limit = 256;
    g_ultra.animated_textures = g_ultra.sky = g_ultra.stars = g_ultra.sun_moon = 0;
    g_ultra.fog = g_ultra.vignette = g_ultra.weather = g_ultra.biome_blend = 0;
    g_ultra.item_lod = 1;
    g_ultra.entity_lod = 16;
    g_ultra.lightmap_rate = 4;
    g_ultra.sound_channels = 8;
    g_ultra.texture_scale = 2;
    g_ultra.atlas_limit = 1024;
    g_ultra.mesh_copies = 0;
    g_ultra.sound_cache_mb = 16;
    g_ultra.model_batch = 1;
    g_ultra.clouds = 2;
    g_ultra.mob_ai_rate = 4;
    g_ultra.mob_ai_distance = 32;
    g_ultra.turbo_wire = 1;
}

static void test_off_is_vanilla(void) {
    g_ultrafps = 0;
    extreme_settings();
    CHECK(ultra_builder_threads(3) == 3);
    CHECK(ultra_chunk_uploads() == 0);
    CHECK(ultra_entity_weight(1.5) == 1.5);
    CHECK(ultra_tile_distance_sq(4096.0) == 4096.0);
    CHECK(ultra_particle_distance_sq() == 1024.0);
    CHECK(ultra_particle_limit(16384) == 16384);
    for (int i = 0; i < 20; i++) CHECK(ultra_lightmap_due());   /* every tick */
    CHECK(ultra_sound_channels(28) == 28);
    CHECK(ultra_texture_skip() == 0);
    CHECK(ultra_atlas_limit(16384) == 16384);
    /* the one setting whose "off" is not the setting's vanilla value: normal mode drops the mesh copies too (vanilla
     * keeps none), whatever UltraFPS's Mesh Copies says */
    CHECK(!ultra_keep_mesh_copies());
    g_ultra.mesh_copies = 1;
    CHECK(!ultra_keep_mesh_copies());
    g_ultra.mesh_copies = 0;
    CHECK(ultra_sound_cache_bytes() == 0);
    CHECK(!ultra_entity_lod_far(1e9));
    CHECK(ultra_frame_cap(120, 0, 0) == 120 && ultra_frame_cap(30, 1, 1) == 30 && ultra_frame_cap(260, 0, 1) == 260);
    CHECK(ultra_render_scale() == 100);
    CHECK(UF_ON(sky) && UF_ON(stars) && UF_ON(sun_moon) && UF_ON(fog) && UF_ON(vignette) && UF_ON(weather));
    CHECK(UF_ON(animated_textures) && UF_ON(biome_blend));
    CHECK(!ultra_model_batch());
    CHECK(ultra_clouds(0) == 0 && ultra_clouds(1) == 1 && ultra_clouds(2) == 2);
    /* the simulation settings: nothing changes what the world does (and a dedicated server never sets the flag) */
    CHECK(ultra_sim_mob_ai_rate() == 1 && !ultra_sim_turbo_wire());
}

static void test_on_follows_settings(void) {
    g_ultrafps = 1;
    extreme_settings();
    CHECK(ultra_builder_threads(3) == 2);
    CHECK(ultra_chunk_uploads() == 4);
    CHECK(ultra_entity_weight(2.0) == 1.0);
    CHECK(ultra_tile_distance_sq(4096.0) == 256.0);
    CHECK(ultra_tile_distance_sq(65536.0) == 65536.0);   /* beacons and end gateways keep their range */
    CHECK(ultra_particle_distance_sq() == 64.0);
    CHECK(ultra_particle_limit(16384) == 256);
    int due = 0;
    for (int i = 0; i < 20; i++) due += ultra_lightmap_due();
    CHECK(due == 5);
    CHECK(ultra_sound_channels(28) == 8);
    CHECK(ultra_texture_skip() == 2);
    CHECK(ultra_atlas_limit(16384) == 1024 && ultra_atlas_limit(512) == 512);
    CHECK(!ultra_keep_mesh_copies());
    g_ultra.mesh_copies = 1;
    CHECK(ultra_keep_mesh_copies());   /* Mesh Copies: Keep */
    g_ultra.mesh_copies = 0;
    CHECK(ultra_sound_cache_bytes() == 16LL << 20);
    CHECK(!ultra_entity_lod_far(15.0 * 15.0) && ultra_entity_lod_far(17.0 * 17.0));
    CHECK(ultra_frame_cap(120, 0, 1) == 30);   /* the fixed cap replaces the slider */
    CHECK(ultra_frame_cap(30, 1, 1) == 30);    /* a menu with no world keeps vanilla's 30 */
    CHECK(ultra_frame_cap(120, 0, 0) == 5);    /* unfocused */
    CHECK(ultra_render_scale() == 50);
    CHECK(!UF_ON(sky) && !UF_ON(stars) && !UF_ON(sun_moon) && !UF_ON(fog) && !UF_ON(vignette) && !UF_ON(weather));
    CHECK(!UF_ON(animated_textures) && !UF_ON(biome_blend));
    CHECK(ultra_model_batch());
    CHECK(ultra_clouds(2) == 0 && ultra_clouds(0) == 0);           /* Clouds: Off */
    g_ultra.clouds = 1;
    CHECK(ultra_clouds(2) == 1 && ultra_clouds(1) == 1 && ultra_clouds(0) == 0);   /* Fast: at most fast */
    g_ultra.clouds = 0;
    CHECK(ultra_clouds(2) == 2 && ultra_clouds(1) == 1);           /* Video Settings' */
    CHECK(ultra_sim_mob_ai_rate() == 4 && ultra_sim_mob_ai_distance_sq() == 32.0 * 32.0);
    CHECK(ultra_sim_turbo_wire());
    /* the defaults: everything a player sees stays vanilla's */
    ultra_defaults(&g_ultra);
    CHECK(ultra_entity_weight(2.0) == 2.0 && ultra_tile_distance_sq(4096.0) == 4096.0);
    CHECK(ultra_particle_distance_sq() == 1024.0 && ultra_render_scale() == 100 && ultra_texture_skip() == 0);
    CHECK(UF_ON(sky) && UF_ON(stars) && UF_ON(sun_moon) && UF_ON(fog) && UF_ON(vignette) && UF_ON(weather));
    CHECK(ultra_frame_cap(120, 0, 1) == 120 && ultra_sound_channels(28) == 28);
    /* the simulation settings start off: the world is vanilla's until one is chosen */
    CHECK(ultra_sim_mob_ai_rate() == 1 && !ultra_sim_turbo_wire());
    /* Batched Models is on by default (drawing only, a rounding step); the software rasteriser's front ends start
     * with no clouds, every other front end with Video Settings' clouds */
    CHECK(ultra_model_batch());
#ifdef SC_SOFTGL
    CHECK(ultra_clouds(2) == 0);
#else
    CHECK(ultra_clouds(2) == 2);
#endif
    g_ultrafps = 0;
}

static void test_table(void) {
    int n = ultra_opt_count();
    CHECK(n >= 20);
    UltraSettings def;
    ultra_defaults(&def);
    for (int i = 0; i < n; i++) {
        const UltraOpt *o = ultra_opt(i);
        CHECK(o && o->key && o->key[0] && o->label && o->label[0]);
        CHECK(o->offset >= 0 && o->offset + (int)sizeof(int) <= (int)sizeof(UltraSettings));
        for (int k = 0; k < i; k++) {
            CHECK(ultra_opt(k)->offset != o->offset);
            CHECK(strcmp(ultra_opt(k)->key, o->key) != 0);
        }
        /* every default is a value the screen can show */
        int v = *(const int *)((const char *)&def + o->offset);
        g_ultra = def;
        ultra_set(o, v);
        CHECK(ultra_get(o) == v);
        char label[160];
        ultra_label(o, label, (int)sizeof label, "ON", "OFF");
        CHECK(!strncmp(label, o->label, strlen(o->label)) && strstr(label, ": ") != NULL);
    }
    CHECK(ultra_opt(-1) == NULL && ultra_opt(n) == NULL);
}

static void test_file(void) {
    /* build/tmp from the project root (as tests/run.sh runs it), tmp from build/ */
    const char *path = file_exists("build/tmp") ? "build/tmp/test_ultrafps.txt" : "tmp/test_ultrafps.txt";
    dir_create_all(file_exists("build/tmp") ? "build/tmp" : "tmp");
    extreme_settings();
    UltraSettings want = g_ultra;
    ultra_save(&g_ultra, path);
    UltraSettings got;
    ultra_defaults(&g_ultra);
    ultra_load(&got, path);
    CHECK(!memcmp(&got, &want, sizeof got));
    CHECK(g_ultra.render_scale == 100);          /* loading into another struct leaves g_ultra alone */
    /* a hand-edited file: out of range is clamped and snapped to the step, an unknown choice keeps the default, an
     * unknown key and a line without a colon are ignored, booleans are true / false */
    FILE *f = fopen(path, "w");
    CHECK(f != NULL);
    if (f) {
        fputs("renderScale:7\r\nentityDistance:63\nparticleLimit:1000\nsky:false\nfog:true\nbogus:3\nnot a setting\n"
              "tileDistance:999\nsoundCacheMb:-5\nbuilderThreads:5\nmobAiRate:9\nmobAiDistance:50\nturboWire:true\n", f);
        fclose(f);
    }
    ultra_load(&got, path);
    CHECK(got.render_scale == 25);
    CHECK(got.entity_distance == 65);
    CHECK(got.particle_limit == 4096);
    CHECK(got.sky == 0 && got.fog == 1);
    CHECK(got.tile_distance == 64);
    CHECK(got.sound_cache_mb == 0);              /* 0 is "Unlimited" */
    CHECK(got.builder_threads == 0);             /* 5 is not a choice: the default */
    CHECK(got.mob_ai_rate == 1);                 /* 9 is not a choice: the default (off) */
    CHECK(got.mob_ai_distance == 48);            /* snapped to the 16-block step */
    CHECK(got.turbo_wire == 1);
    /* no file: the defaults */
    remove(path);
    ultra_load(&got, path);
    UltraSettings def;
    ultra_defaults(&def);
    CHECK(!memcmp(&got, &def, sizeof got));
    /* ultra_save_current writes nothing with the mode off */
    ultra_set_path(path);
    g_ultrafps = 0;
    ultra_save_current();
    CHECK(!file_exists(path));
    g_ultrafps = 1;
    ultra_save_current();
    CHECK(file_exists(path));
    g_ultrafps = 0;
    remove(path);
}

/* memprofile.h. With SC_MEMORY_PROFILE set (a suite run under a forced profile) the environment outranks everything,
 * so only that is checked. */
static void test_memory_profile(void) {
    CHECK(memp_parse("low") == MEMP_LOW && memp_parse("balanced") == MEMP_BALANCED && memp_parse("high") == MEMP_HIGH);
    CHECK(memp_parse("High") < 0 && memp_parse("") < 0 && memp_parse(NULL) < 0);
    for (int p = 0; p < MEMP_COUNT; p++) CHECK(memp_parse(memp_name(p)) == p && memp_label(p)[0]);
    const char *env = getenv("SC_MEMORY_PROFILE");
    if (env && memp_parse(env) >= 0) {
        memp_set(MEMP_LOW);
        memp_set_override(MEMP_HIGH);
        CHECK(memp_get() == memp_parse(env));
        memp_set_override(-1);
        memp_set(MEMP_BALANCED);
        return;
    }
    /* balanced is the engine as it was: every cache off, every copy kept */
    memp_set_override(-1);
    CHECK(memp_get() == MEMP_BALANCED);
    CHECK(memp_keep_mesh_copies() && !memp_mesh_prefetch() && !memp_park_columns());
    CHECK(memp_cache_room(MEMP_CACHE_MESHES, 0) == 0 && memp_sound_cache_bytes() == 0 && !memp_trim_heap());
    memp_set(MEMP_LOW);
    CHECK(memp_get() == MEMP_LOW && !memp_keep_mesh_copies() && memp_sound_cache_bytes() > 0 && memp_trim_heap());
    CHECK(!memp_mesh_prefetch() && !memp_park_columns() && memp_cache_room(MEMP_CACHE_MESHES, 0) == 0);
    memp_set(MEMP_HIGH);
    CHECK(memp_get() == MEMP_HIGH && memp_keep_mesh_copies() && memp_mesh_prefetch() && memp_park_columns());
    CHECK(!memp_trim_heap() && memp_sound_cache_bytes() == 0);
    /* the machine's memory, asked at run time: the figure the system gives is no more than the machine has (or -1,
     * where the system cannot be asked), the margin is within its bounds, and a cache's room shrinks by exactly
     * what it took between two readings and turns into a demand to give back once it would hold more than the
     * machine */
    long long phys = memp_phys_bytes(), avail = memp_avail_bytes(), margin = memp_margin_bytes();
    printf("memory profile high: %.0f MB physical, %.0f MB available, %.0f MB margin\n", phys / 1048576.0,
           avail / 1048576.0, margin / 1048576.0);
    CHECK(phys >= 64LL << 20 && (avail == -1 || (avail >= 0 && avail <= phys)));
    CHECK((margin >= 512LL << 20 && margin <= 2048LL << 20) || getenv("SC_MEMORY_MARGIN"));
#if defined(_WIN32) || defined(__linux__)
    CHECK(avail >= 0);                            /* GlobalMemoryStatusEx, /proc/meminfo */
#endif
    long long r0 = memp_cache_room(MEMP_CACHE_MESHES, 0), r1 = memp_cache_room(MEMP_CACHE_MESHES, 100LL << 20);
    CHECK(r1 <= r0 && (r0 == 0 || r1 == 0 || r0 - r1 == 100LL << 20 || r1 < 0));
    CHECK(memp_cache_room(MEMP_CACHE_MESHES, phys * 2) < 0);
    CHECK(memp_cache_room(-1, 0) == 0 && memp_cache_room(MEMP_CACHE_COUNT, 0) == 0);
    /* --memory-profile outranks options.txt, which is read after it; the settings screen clears it */
    memp_set_override(MEMP_LOW);
    memp_set(MEMP_HIGH);
    CHECK(memp_get() == MEMP_LOW);
    memp_set_override(-1);
    CHECK(memp_get() == MEMP_HIGH);
    memp_set_override(7);                         /* not a profile: no override */
    CHECK(memp_get() == MEMP_HIGH);
    memp_set(MEMP_BALANCED);
    memp_heap_trim_soon();                        /* balanced: does nothing, and must not crash */
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;
    test_off_is_vanilla();
    test_on_follows_settings();
    test_table();
    test_file();
    test_memory_profile();
    printf("test_ultrafps: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
