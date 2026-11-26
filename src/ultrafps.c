/* ultrafps.c - UltraFPS mode: the flag, the settings and their file (see ultrafps.h). No GL and no GUI here, so the
 * dedicated server and the unit tests link it as they link options.c; the settings screen is in gui_ultrafps.c. */
#include "ultrafps.h"
#include "util.h"
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int g_ultrafps;
UltraSettings g_ultra;
static char g_path[1300];

/* The defaults are what --ultrafps alone gives. Everything a player would see stays as vanilla draws it - the
 * picture only changes when a setting is moved - except the two caps that cost nothing visible on a normal scene
 * (a 4096-particle list is rarely full; a window in the background is not being looked at). The memory settings,
 * which are invisible, start at their saving values. */
void ultra_defaults(UltraSettings *u) {
    memset(u, 0, sizeof *u);
    u->builder_threads = 0;
    u->chunk_uploads = 0;
    u->render_scale = 100;
    u->frame_cap = 0;
    u->unfocused_fps = 10;
    u->entity_distance = 100;
    u->tile_distance = 64;
    u->particle_distance = 32;
    u->particle_limit = 4096;
    u->animated_textures = 1;
    u->sky = u->stars = u->sun_moon = u->fog = u->vignette = u->weather = 1;
    u->biome_blend = 1;
    u->item_lod = 0;
    u->entity_lod = 0;
    u->lightmap_rate = 1;
    u->sound_channels = 28;
    u->texture_scale = 0;
    u->atlas_limit = 0;
    u->mesh_copies = 0;
    u->sound_cache_mb = 32;
    u->model_batch = 1;
    /* the software rasteriser's front ends (tty, DRM): the fancy clouds were 18.5 % of its frame */
#ifdef SC_SOFTGL
    u->clouds = 2;
#else
    u->clouds = 0;
#endif
    /* the simulation settings start off: the world does what vanilla's does until one is chosen */
    u->mob_ai_rate = 1;
    u->mob_ai_distance = 48;
    u->turbo_wire = 0;
}

/* ------------------------------------------------------------------ the table */
#define OFF(f) (int)offsetof(UltraSettings, f)

static const int THREAD_V[] = {0, 1, 2, 3, 4, 6, 8};
static const char *const THREAD_N[] = {"Auto", "1", "2", "3", "4", "6", "8"};
static const int UPLOAD_V[] = {0, 1, 2, 4, 8, 16, 32};
static const char *const UPLOAD_N[] = {"Auto", "1", "2", "4", "8", "16", "32"};
static const int CAP_V[] = {0, 15, 20, 24, 30, 40, 45, 50, 60, 72, 75, 90, 100, 120, 144, 165, 200, 240};
static const char *const CAP_N[] = {"Video Settings", "15 fps", "20 fps", "24 fps", "30 fps", "40 fps", "45 fps",
                                    "50 fps", "60 fps", "72 fps", "75 fps", "90 fps", "100 fps", "120 fps", "144 fps",
                                    "165 fps", "200 fps", "240 fps"};
static const int UNFOCUS_V[] = {0, 1, 5, 10, 15, 30, 60};
static const char *const UNFOCUS_N[] = {"Off", "1 fps", "5 fps", "10 fps", "15 fps", "30 fps", "60 fps"};
static const int PLIMIT_V[] = {256, 512, 1024, 2048, 4096, 8192, 16384};
static const char *const PLIMIT_N[] = {"256", "512", "1024", "2048", "4096", "8192", "16384"};
static const int TEXSCALE_V[] = {0, 1, 2, 3};
static const char *const TEXSCALE_N[] = {"Full", "Half", "Quarter", "Eighth"};
static const int ATLAS_V[] = {0, 8192, 4096, 2048, 1024};
static const char *const ATLAS_N[] = {"Driver", "8192", "4096", "2048", "1024"};
static const int ITEMLOD_V[] = {0, 1};
static const char *const ITEMLOD_N[] = {"Fancy", "Fast"};
static const int LMRATE_V[] = {1, 2, 3, 4, 5, 10};
static const char *const LMRATE_N[] = {"Every Tick", "Every 2 Ticks", "Every 3 Ticks", "Every 4 Ticks",
                                       "Every 5 Ticks", "Every 10 Ticks"};
static const int MESH_V[] = {0, 1};
static const char *const MESH_N[] = {"Drop", "Keep"};
static const int CLOUDS_V[] = {0, 1, 2};
static const char *const CLOUDS_N[] = {"Video Settings", "Fast", "Off"};
static const int AIRATE_V[] = {1, 2, 3, 4};
static const char *const AIRATE_N[] = {"Every Tick", "Every 2 Ticks", "Every 3 Ticks", "Every 4 Ticks"};

#define CHOICE(key, label, f, V, N, apply) \
    { key, label, UOPT_CHOICE, OFF(f), 0, 0, 0, (int)(sizeof V / sizeof V[0]), V, N, NULL, 0, NULL, apply }
#define RANGE(key, label, f, lo, hi, st, unit, zl, apply) \
    { key, label, UOPT_RANGE, OFF(f), lo, hi, st, 0, NULL, NULL, unit, (zl) != NULL, zl, apply }
#define BOOL(key, label, f, apply) \
    { key, label, UOPT_BOOL, OFF(f), 0, 1, 1, 0, NULL, NULL, NULL, 0, NULL, apply }

/* Screen order: two columns, so neighbours belong together. */
static const UltraOpt OPTS[] = {
    RANGE("renderScale", "Render Scale", render_scale, 25, 100, 5, "%", NULL, UAPPLY_NOW),
    CHOICE("frameCap", "Frame Cap", frame_cap, CAP_V, CAP_N, UAPPLY_NOW),
    CHOICE("unfocusedFps", "Unfocused Cap", unfocused_fps, UNFOCUS_V, UNFOCUS_N, UAPPLY_NOW),
    CHOICE("chunkUploads", "Chunk Updates", chunk_uploads, UPLOAD_V, UPLOAD_N, UAPPLY_NOW),
    CHOICE("builderThreads", "Chunk Builders", builder_threads, THREAD_V, THREAD_N, UAPPLY_RESTART),
    BOOL("biomeBlend", "Biome Blend", biome_blend, UAPPLY_CHUNKS),
    RANGE("entityDistance", "Entity Distance", entity_distance, 25, 100, 5, "%", NULL, UAPPLY_NOW),
    RANGE("tileDistance", "Block Entities", tile_distance, 8, 64, 8, " blocks", NULL, UAPPLY_NOW),
    RANGE("entityLod", "Entity Detail", entity_lod, 0, 64, 8, " blocks", "Full", UAPPLY_NOW),
    CHOICE("itemLod", "Dropped Items", item_lod, ITEMLOD_V, ITEMLOD_N, UAPPLY_NOW),
    RANGE("particleDistance", "Particle Distance", particle_distance, 4, 32, 4, " blocks", NULL, UAPPLY_NOW),
    CHOICE("particleLimit", "Particle Limit", particle_limit, PLIMIT_V, PLIMIT_N, UAPPLY_NOW),
    BOOL("sky", "Sky", sky, UAPPLY_NOW),
    BOOL("stars", "Stars", stars, UAPPLY_NOW),
    BOOL("sunMoon", "Sun & Moon", sun_moon, UAPPLY_NOW),
    BOOL("fog", "Fog", fog, UAPPLY_NOW),
    BOOL("weather", "Weather", weather, UAPPLY_NOW),
    BOOL("vignette", "Vignette", vignette, UAPPLY_NOW),
    BOOL("animatedTextures", "Animated Textures", animated_textures, UAPPLY_NOW),
    CHOICE("lightmapRate", "Lightmap", lightmap_rate, LMRATE_V, LMRATE_N, UAPPLY_NOW),
    CHOICE("textureScale", "Textures", texture_scale, TEXSCALE_V, TEXSCALE_N, UAPPLY_RESOURCES),
    CHOICE("atlasLimit", "Atlas Limit", atlas_limit, ATLAS_V, ATLAS_N, UAPPLY_RESOURCES),
    RANGE("soundChannels", "Sound Channels", sound_channels, 4, 28, 4, "", NULL, UAPPLY_NOW),
    RANGE("soundCacheMb", "Sound Cache", sound_cache_mb, 0, 256, 8, " MB", "Unlimited", UAPPLY_NOW),
    CHOICE("meshCopies", "Mesh Copies", mesh_copies, MESH_V, MESH_N, UAPPLY_CHUNKS),
    BOOL("modelBatch", "Batched Models", model_batch, UAPPLY_NOW),
    CHOICE("clouds", "Clouds", clouds, CLOUDS_V, CLOUDS_N, UAPPLY_NOW),
    BOOL("turboWire", "Turbo Redstone", turbo_wire, UAPPLY_NOW),
    CHOICE("mobAiRate", "Far Mob AI", mob_ai_rate, AIRATE_V, AIRATE_N, UAPPLY_NOW),
    RANGE("mobAiDistance", "Far Mob Range", mob_ai_distance, 16, 128, 16, " blocks", NULL, UAPPLY_NOW),
};
enum { NOPTS = (int)(sizeof OPTS / sizeof OPTS[0]) };

int ultra_opt_count(void) { return NOPTS; }
const UltraOpt *ultra_opt(int i) { return i >= 0 && i < NOPTS ? &OPTS[i] : NULL; }

int ultra_get(const UltraOpt *o) { return *(const int *)((const char *)&g_ultra + o->offset); }

/* a value the setting can hold: a range is clamped and snapped to its step, a choice must be one of its values (an
 * unknown one, from a hand-edited file, falls back to the default) */
static int ultra_valid(const UltraOpt *o, int v, int fallback) {
    if (o->kind == UOPT_BOOL) return v != 0;
    if (o->kind == UOPT_RANGE) {
        if (o->zero_name && v <= 0) return 0;
        if (v < o->min) v = o->min;
        if (v > o->max) v = o->max;
        if (o->step > 1) v = o->min + (v - o->min + o->step / 2) / o->step * o->step;
        return v;
    }
    for (int i = 0; i < o->nchoices; i++) if (o->values[i] == v) return v;
    return fallback;
}

void ultra_set(const UltraOpt *o, int v) {
    int *p = (int *)((char *)&g_ultra + o->offset);
    *p = ultra_valid(o, v, *p);
}

void ultra_label(const UltraOpt *o, char *out, int n, const char *on, const char *off) {
    int v = ultra_get(o);
    if (o->kind == UOPT_BOOL) { snprintf(out, (size_t)n, "%s: %s", o->label, v ? on : off); return; }
    if (o->kind == UOPT_RANGE) {
        if (o->zero_name && v == 0) snprintf(out, (size_t)n, "%s: %s", o->label, o->zero_label);
        else snprintf(out, (size_t)n, "%s: %d%s", o->label, v, o->unit ? o->unit : "");
        return;
    }
    for (int i = 0; i < o->nchoices; i++)
        if (o->values[i] == v) { snprintf(out, (size_t)n, "%s: %s", o->label, o->names[i]); return; }
    snprintf(out, (size_t)n, "%s: %d", o->label, v);
}

/* ------------------------------------------------------------------ the file */
void ultra_load(UltraSettings *u, const char *path) {
    ultra_defaults(u);
    size_t n;
    char *text = (char *)file_read(path, &n);
    if (!text) return;
    UltraSettings saved = g_ultra;
    g_ultra = *u;                     /* ultra_set writes g_ultra */
    for (char *line = strtok(text, "\r\n"); line; line = strtok(NULL, "\r\n")) {
        char *colon = strchr(line, ':');
        if (!colon) continue;
        *colon = 0;
        const char *val = colon + 1;
        for (int i = 0; i < NOPTS; i++) {
            if (strcmp(OPTS[i].key, line)) continue;
            int v = !strcmp(val, "true") ? 1 : !strcmp(val, "false") ? 0 : atoi(val);
            ultra_set(&OPTS[i], v);
            break;
        }
    }
    *u = g_ultra;
    if (u != &g_ultra) g_ultra = saved;
    free(text);
}

void ultra_save(const UltraSettings *u, const char *path) {
    FILE *f = fopen(path, "w");
    if (!f) { log_warn("ultrafps: could not save %s", path); return; }
    fprintf(f, "# SlopCraft UltraFPS settings (used only with --ultrafps; options.txt is vanilla's)\n");
    for (int i = 0; i < NOPTS; i++) {
        int v = *(const int *)((const char *)u + OPTS[i].offset);
        if (OPTS[i].kind == UOPT_BOOL) fprintf(f, "%s:%s\n", OPTS[i].key, v ? "true" : "false");
        else fprintf(f, "%s:%d\n", OPTS[i].key, v);
    }
    fclose(f);
}

void ultra_set_path(const char *path) { snprintf(g_path, sizeof g_path, "%s", path); }
void ultra_save_current(void) { if (g_ultrafps && g_path[0]) ultra_save(&g_ultra, g_path); }

/* ------------------------------------------------------------------ what the engine reads */
int ultra_builder_threads(int automatic) {
    if (!g_ultrafps || g_ultra.builder_threads <= 0) return automatic;
    return g_ultra.builder_threads;
}

int ultra_chunk_uploads(void) { return g_ultrafps ? g_ultra.chunk_uploads : 0; }

double ultra_entity_weight(double vanilla_weight) {
    if (!g_ultrafps) return vanilla_weight;
    return vanilla_weight * (double)g_ultra.entity_distance / 100.0;
}

double ultra_tile_distance_sq(double vanilla_sq) {
    if (!g_ultrafps) return vanilla_sq;
    double d = (double)g_ultra.tile_distance, d2 = d * d;
    return vanilla_sq > 4096.0 ? vanilla_sq : d2 < vanilla_sq ? d2 : vanilla_sq;   /* beacons keep their 256 */
}

double ultra_particle_distance_sq(void) {
    if (!g_ultrafps) return 1024.0;
    double d = (double)g_ultra.particle_distance;
    return d * d;
}

int ultra_particle_limit(int vanilla_cap) {
    if (!g_ultrafps) return vanilla_cap;
    return g_ultra.particle_limit < vanilla_cap ? g_ultra.particle_limit : vanilla_cap;
}

/* once a client tick (rw_tick): whether this tick's EntityRenderer.lightmapUpdateNeeded is honoured */
int ultra_lightmap_due(void) {
    static unsigned n;
    if (!g_ultrafps || g_ultra.lightmap_rate <= 1) return 1;
    return n++ % (unsigned)g_ultra.lightmap_rate == 0;
}

int ultra_sound_channels(int vanilla_count) {
    if (!g_ultrafps) return vanilla_count;
    int n = g_ultra.sound_channels;
    return n < 1 ? 1 : n > vanilla_count ? vanilla_count : n;
}

int ultra_texture_skip(void) { return g_ultrafps ? g_ultra.texture_scale : 0; }

int ultra_atlas_limit(int driver_max) {
    if (!g_ultrafps || g_ultra.atlas_limit <= 0) return driver_max;
    return g_ultra.atlas_limit < driver_max ? g_ultra.atlas_limit : driver_max;
}

/* Normal mode drops the copies too (render_chunks.c mesh_drop_cpu): vanilla keeps none, nothing drawn changes, and a
 * region is then compacted on the GPU, which costs less than re-uploading it from the CPU. Only UltraFPS's "Mesh
 * Copies: Keep" keeps them. */
int ultra_keep_mesh_copies(void) { return g_ultrafps && g_ultra.mesh_copies; }

long long ultra_sound_cache_bytes(void) {
    if (!g_ultrafps || g_ultra.sound_cache_mb <= 0) return 0;
    return (long long)g_ultra.sound_cache_mb << 20;
}

int ultra_entity_lod_far(double dist_sq) {
    if (!g_ultrafps || g_ultra.entity_lod <= 0) return 0;
    double d = (double)g_ultra.entity_lod;
    return dist_sq > d * d;
}

int ultra_frame_cap(int vanilla_cap, int menu, int focused) {
    if (!g_ultrafps) return vanilla_cap;
    int cap = !menu && g_ultra.frame_cap > 0 ? g_ultra.frame_cap : vanilla_cap;
    if (!focused && g_ultra.unfocused_fps > 0 && g_ultra.unfocused_fps < cap) cap = g_ultra.unfocused_fps;
    return cap;
}

int ultra_render_scale(void) {
    if (!g_ultrafps) return 100;
    int s = g_ultra.render_scale;
    return s < 25 ? 25 : s > 100 ? 100 : s;
}

int ultra_model_batch(void) { return g_ultrafps && g_ultra.model_batch; }

int ultra_clouds(int vanilla_clouds) {
    if (!g_ultrafps || g_ultra.clouds <= 0) return vanilla_clouds;
    if (g_ultra.clouds >= 2) return 0;
    return vanilla_clouds < 1 ? vanilla_clouds : 1;
}

/* ------------------------------------------------------------------ the simulation (integrated server only) */
int ultra_sim_mob_ai_rate(void) {
    if (!g_ultrafps) return 1;
    int r = g_ultra.mob_ai_rate;
    return r < 1 ? 1 : r > 4 ? 4 : r;
}

double ultra_sim_mob_ai_distance_sq(void) {
    double d = (double)(g_ultra.mob_ai_distance > 0 ? g_ultra.mob_ai_distance : 48);
    return d * d;
}

int ultra_sim_turbo_wire(void) { return g_ultrafps && g_ultra.turbo_wire; }

const char *ultra_forge_refusal(void) {
    return "UltraFPS mode (--ultrafps) does not run the Forge layer, so .jar mods are not loaded; "
           "start without --ultrafps to use them (Lua mods load either way)";
}
