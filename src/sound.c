/* sound.c - port of SoundHandler / SoundManager / SoundEventAccessor / MusicTicker (1.12.2) on top of our own
 * Vorbis decoder and a software mixer.
 *
 * Threads:
 *   game thread   - sound_* API: event lookup, variant selection, channel allocation, gains from listener.
 *   loader thread - reads .ogg assets; fully decodes non-streaming sounds into a PCM cache, opens streaming
 *                   decoders for "stream": true sounds (music, records) so the game never hitches.
 *   audio thread  - backend output thread calling mix(): resamples (pitch) + pans every channel, decoding
 *                   streams incrementally into per-channel buffers.
 * Everything shared (channels, cache entry state, load queue) is guarded by one mutex. The audio thread decodes
 * the streams' next stretch with it released (the decoder state is taken out of the channel meanwhile), so the
 * game thread's play / update / tick never waits on a Vorbis decode. */
#include "sound.h"
#include "audio.h"
#include "vorbis.h"
#include "assets.h"
#include "util.h"
#include "options.h"
#include "events.h"
#include "entity.h"
#include "player.h"
#include "world.h"
#include "mathx.h"
#include "ultrafps.h"   /* UltraFPS: sound channel count, decoded sound cache cap */
#include "memprofile.h" /* the memory profile: the decoded sound cache cap (low) */
#include "simd.h"       /* the mixer's output conversion */
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* paulscode SoundSystemConfig defaults (Minecraft sets no others): 28 normal and 4 streaming sources */
#define MAX_NORMAL 28
#define MAX_STREAM 4
#define MAX_CHANNELS (MAX_NORMAL + MAX_STREAM)
#define MIX_CHUNK 1024

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#ifndef M_SQRT2
#define M_SQRT2 1.41421356237309504880
#endif

/* ---- sounds.json registry ---- */

typedef struct {
    char *name;        /* file: "dig/stone1" (optionally "ns:path"); event: "entity.foo.bar" */
    float volume, pitch;
    int weight;
    int stream;
    int is_event;
    float att_dist;
} SoundDef;

typedef struct {
    SoundDef *defs;
    int count;
    char *subtitle;    /* SoundList.getSubtitle: translation key from sounds.json "subtitle", or NULL */
} SoundEvt;

typedef struct {
    const SoundDef *leaf;
    float volume, pitch;
    int stream;
} Picked;

/* ---- decoded PCM cache ---- */

enum { PCM_NEW, PCM_QUEUED, PCM_READY, PCM_FAILED };

typedef struct Pcm {
    char ns[32];
    char path[160];    /* "sounds/dig/stone1.ogg" */
    int state;
    int16_t *data;
    int channels, rate;
    int64_t frames;
    uint64_t last_use;   /* UltraFPS: the play count when it was last started, for the cache cap's eviction */
    struct Pcm *qnext;   /* the loader's queue (PCM_QUEUED) */
} Pcm;

/* ---- channels ---- */

enum { STREAM_NEED_OPEN, STREAM_OPENING, STREAM_OPEN, STREAM_FAILED };

typedef struct {
    int active;
    uint32_t id;
    uint32_t seq;
    char event[96];
    int category;
    int positional;
    double x, y, z;
    float volume;      /* ISound.getVolume(): requested volume * Sound.volume */
    float pitch;       /* clamped */
    float att_dist;
    float vol_factor, pitch_factor;   /* the picked Sound's volume/pitch (sounds.json), for tickable updates */
    /* source */
    int stream;
    Pcm *pcm;
    char ns[32], path[160];
    int stream_state;
    VorbisFile *vf;
    int16_t *sbuf;
    int sbuf_cap;      /* frames */
    int64_t sbase;
    int slen;
    int seof;
    int src_channels, src_rate;
    double pos;
    /* gains */
    float gl, gr;      /* target (game thread) */
    float cur_gl, cur_gr;
    int gains_started;
    int paused;        /* SoundManager.pauseAllSounds */
    int loop;          /* repeat with repeatDelay 0: paulscode loops the source */
    int filling;       /* the audio thread holds vf / sbuf, decoding outside the lock (mix_callback) */
} Channel;

/* SoundManager.playDelayedSound / delayedSounds: started when the tick counter reaches `due` */
typedef struct { int used; int64_t due; char event[96]; int category; float x, y, z, volume, pitch; } Delayed;

/* SoundManager.playingSounds + playingSoundsStopTime (+ tickableSounds): every sound playSound started, from its start
 * until updateAllSounds finds its source not playing at least 20 ticks after it began. The source itself stays with
 * paulscode until then, so `src` keeps what is needed to start it again: resumeAllSounds calls play() on every entry,
 * which restarts one that has already finished. Kept in insertion order, the order tickableSounds updates in. */
typedef struct {
    uint32_t id;
    int64_t stop_time;
    Channel src;                 /* the source as created (position, volume and pitch follow the tickable updates) */
    SoundTickFn tick;            /* ITickableSound.update, NULL for a plain ISound */
    SoundTickState st;
    unsigned char ctx[SOUND_TICK_CTX];
} Entry;

static struct {
    int inited;        /* sound_init succeeded (registry loaded) */
    int device;        /* output device open */
    AudioMutex *lock;
    AudioThread *loader;
    volatile int quit;

    StrMap events;     /* name -> SoundEvt* */
    StrMap pcm;        /* "ns:path" -> Pcm* (game thread only; entries are never freed before shutdown) */
    StrMap warned;

    Channel ch[MAX_CHANNELS];
    uint32_t next_id, next_seq;
    Pcm *q_first, *q_last;   /* the sounds waiting for the loader, oldest first (no limit: none is ever dropped) */

    float *mixbuf;

    /* listener: paulscode's ListenerData, as SoundManager.setListener last set it (it is never reset to "no
     * listener": in the menus a sound is placed relative to wherever the player last was) */
    float lx, ly, lz;
    float lat[3], lup[3];
    float last_level[SC_COUNT];   /* SoundHandler.setSoundLevel: the category levels the sounds were last set to */

    Entry *entries;
    int n_entries, cap_entries;

    /* MusicTicker */
    int music_has_current;
    uint32_t music_handle;
    int music_type;
    int time_until_next_music;
    int credits_screen, end_boss;

    uint32_t rng;
    Delayed delayed[64];
    int64_t play_ticks;   /* SoundManager.playTime */

    /* the high memory profile's decode-ahead (pcm_ahead): every sound file of the registry, in its order, and how far
     * along it the loader has been given work; NULL until the first tick that wants it */
    Pcm **ahead;
    int ahead_n, ahead_pos;
    /* sound_cache_stats: plays of a non-streamed sound, the ones that found it still to be decoded, and the loader's
     * decodes with the wall time they took */
    int plays, cold_plays, decodes;
    double decode_seconds;
} S;

/* ------------------------------------------------------------------------------------------------ */

static uint32_t rnd_next(void) {
    uint32_t x = S.rng ? S.rng : 0x9e3779b9u;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    S.rng = x;
    return x;
}

static int rnd_int(int n) { return n <= 0 ? 0 : (int)(rnd_next() % (uint32_t)n); }

/* MathHelper.getInt(rand, min, max) */
static int rnd_range(int mn, int mx) { return mn >= mx ? mn : rnd_int(mx - mn + 1) + mn; }

static float snd_clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

static float category_level(int category) {
    if (category < 0 || category >= SC_COUNT) return 1.0f;
    return snd_clampf(g_options.sound_volume[category], 0.0f, 1.0f);
}

static const char *strip_ns(const char *name) {
    if (!strncmp(name, "minecraft:", 10)) return name + 10;
    return name;
}

/* ------------------------------------------------------------------------------------------------ */
/* sounds.json                                                                                      */

static void split_sound_location(const char *name, char *ns, size_t nsz, char *path, size_t psz) {
    const char *colon = strchr(name, ':');
    if (colon) {
        size_t l = (size_t)(colon - name);
        if (l >= nsz) l = nsz - 1;
        memcpy(ns, name, l);
        ns[l] = 0;
        snprintf(path, psz, "sounds/%s.ogg", colon + 1);
    } else {
        snprintf(ns, nsz, "minecraft");
        snprintf(path, psz, "sounds/%s.ogg", name);
    }
}

/* SoundEvent.REGISTRY.getKeys() for /playsound and /stopsound tab completion (commands agent): the sounds.json event
 * names as "minecraft:<event>" in file order, read once on first use (no audio device needed) */
int sound_event_names(const char *const **out) {
    static char **names;
    static int count, done;
    if (!done) {
        done = 1;
        size_t len;
        uint8_t *txt = assets_load("minecraft", "sounds.json", &len);
        JVal *root = txt ? json_parse((const char *)txt) : NULL;
        free(txt);
        for (int i = 0; root && root->type == J_OBJ && i < root->count; i++) {
            char b[160];
            snprintf(b, sizeof b, "minecraft:%s", strip_ns(root->keys[i]));
            names = xrealloc(names, sizeof(char *) * (size_t)(count + 1));
            names[count++] = xstrdup(b);
        }
        json_free(root);
    }
    *out = (const char *const *)names;
    return count;
}

/* one sounds.json of a domain (SoundHandler.onResourceManagerReload reads every copy, default resources first, then
 * the resource packs bottom up; "replace" drops what the lower copies defined) */
typedef struct { const char *domain; int nevents, nsounds, missing; } SoundsJsonLoad;

static void load_sounds_copy(void *ctx, const uint8_t *data, size_t data_len) {
    SoundsJsonLoad *ld = ctx;
    (void)data_len;
    JVal *root = json_parse((const char *)data);
    if (!root || root->type != J_OBJ) { log_warn("sound: invalid sounds.json"); json_free(root); return; }
    int nevents = 0, nsounds = 0, missing = 0;
    for (int i = 0; i < root->count; i++) {
        char evbuf[128];
        snprintf(evbuf, sizeof evbuf, "%s%s%s", strcmp(ld->domain, "minecraft") ? ld->domain : "",
                 strcmp(ld->domain, "minecraft") ? ":" : "", root->keys[i]);   /* new ResourceLocation(domain, key) */
        const char *evname = strip_ns(evbuf);
        JVal *entry = root->items[i];
        if (!entry || entry->type != J_OBJ) continue;
        JVal *arr = json_get(entry, "sounds");
        SoundEvt *ev = strmap_get(&S.events, evname);
        int replace = json_bool(entry, "replace", 0);
        if (!ev) {
            ev = xcalloc(1, sizeof *ev);
            strmap_put(&S.events, evname, ev);
            nevents++;
        } else if (replace) {
            for (int k = 0; k < ev->count; k++) free(ev->defs[k].name);
            ev->count = 0;
        }
        /* SoundHandler.loadSoundResource: a new SoundEventAccessor (with this entry's subtitle) when the event is new
         * or replaced */
        if (ev->count == 0) {
            free(ev->subtitle);
            const char *sub = json_str(entry, "subtitle", NULL);
            ev->subtitle = sub ? xstrdup(sub) : NULL;
        }
        if (!arr || arr->type != J_ARR) continue;
        ev->defs = xrealloc(ev->defs, (size_t)(ev->count + arr->count) * sizeof(SoundDef));
        for (int j = 0; j < arr->count; j++) {
            JVal *s = arr->items[j];
            SoundDef d;
            memset(&d, 0, sizeof d);
            d.volume = 1; d.pitch = 1; d.weight = 1; d.att_dist = 16;
            const char *name = NULL;
            if (s->type == J_STR) name = s->str;
            else if (s->type == J_OBJ) {
                name = json_str(s, "name", NULL);
                d.volume = (float)json_num(s, "volume", 1.0);
                d.pitch = (float)json_num(s, "pitch", 1.0);
                d.weight = (int)json_num(s, "weight", 1.0);
                d.stream = json_bool(s, "stream", 0);
                /* 1.12 Sound has no attenuation_distance (added in 1.13): SoundManager always uses 16 blocks */
                const char *type = json_str(s, "type", "file");
                if (!strcmp(type, "event")) d.is_event = 1;
                else if (strcmp(type, "file") != 0) { log_warn("sound: invalid type '%s' in %s", type, evname); continue; }
            }
            if (!name || d.volume <= 0 || d.pitch <= 0 || d.weight <= 0) continue;
            if (!d.is_event) {
                char ns[32], path[160];
                split_sound_location(name, ns, sizeof ns, path, sizeof path);
                if (!assets_exists(ns, path)) { missing++; continue; }   /* SoundHandler.validateSoundResource */
            }
            d.name = xstrdup(d.is_event ? strip_ns(name) : name);
            ev->defs[ev->count++] = d;
            nsounds++;
        }
    }
    json_free(root);
    ld->nevents += nevents;
    ld->nsounds += nsounds;
    ld->missing += missing;
}

int (*g_sound_mod_domains_hook)(const char **out, int max);
int (*g_sound_mod_music_hook)(int dimension, char *event, int event_size, int *min_delay, int *max_delay);

static int load_sounds_json(void) {
    SoundsJsonLoad ld = {"minecraft", 0, 0, 0};
    const char *mod_domains[64];
    int nmod = g_sound_mod_domains_hook ? g_sound_mod_domains_hook(mod_domains, 64) : 0;
    if (!assets_load_all("minecraft", "sounds.json", load_sounds_copy, &ld)) { log_warn("sound: sounds.json not found"); return 0; }
    /* the mods' own domains (IResourceManager.getResourceDomains: FML's resource pack of each mod) */
    for (int i = 0; i < nmod; i++) {
        if (!strcmp(mod_domains[i], "minecraft")) continue;
        ld.domain = mod_domains[i];
        assets_load_all(mod_domains[i], "sounds.json", load_sounds_copy, &ld);
    }
    /* the other domains of the selected resource packs */
    for (int i = 0; i < assets_active_pack_count(); i++) {
        const AssetPack *pk = assets_active_pack_at(i);
        for (int d = 0; d < pk->domain_count; d++) {
            int seen = !strcmp(pk->domains[d], "minecraft");
            for (int j = 0; j < nmod && !seen; j++) seen = !strcmp(mod_domains[j], pk->domains[d]);
            for (int j = 0; j < i && !seen; j++)
                for (int k = 0; k < assets_active_pack_at(j)->domain_count && !seen; k++)
                    seen = !strcmp(assets_active_pack_at(j)->domains[k], pk->domains[d]);
            if (seen) continue;
            ld.domain = pk->domains[d];
            assets_load_all(pk->domains[d], "sounds.json", load_sounds_copy, &ld);
        }
    }
    log_info("sound: %d sound events, %d sounds (%d missing files)", ld.nevents, ld.nsounds, ld.missing);
    return ld.nevents > 0;
}

static int event_weight(const SoundEvt *ev, int depth) {
    if (!ev || depth > 16) return 0;
    int total = 0;
    for (int i = 0; i < ev->count; i++) {
        const SoundDef *d = &ev->defs[i];
        /* SoundHandler's event-reference accessor weighs as much as the whole referenced event */
        total += d->is_event ? event_weight(strmap_get(&S.events, d->name), depth + 1) : d->weight;
    }
    return total;
}

/* SoundEventAccessor.cloneEntry, with nested "event" references multiplying volume/pitch */
static int pick_sound(const SoundEvt *ev, int depth, Picked *out) {
    int total = event_weight(ev, depth);
    if (total <= 0) return 0;
    int r = rnd_int(total);
    for (int i = 0; i < ev->count; i++) {
        const SoundDef *d = &ev->defs[i];
        const SoundEvt *ref = d->is_event ? strmap_get(&S.events, d->name) : NULL;
        int w = d->is_event ? event_weight(ref, depth + 1) : d->weight;
        r -= w;
        if (r >= 0) continue;
        if (d->is_event) {
            if (!pick_sound(ref, depth + 1, out)) return 0;
            out->volume *= d->volume;
            out->pitch *= d->pitch;
            out->stream = out->stream || d->stream;
            return 1;
        }
        out->leaf = d;
        out->volume = d->volume;
        out->pitch = d->pitch;
        out->stream = d->stream;
        return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------------------------------------ */
/* channels (all functions here expect the lock to be held)                                         */

static void channel_release(Channel *c) {
    if (!c->active) return;
    if (c->vf) vorbis_close(c->vf);
    free(c->sbuf);
    /* a stream still being opened by the loader is detected there through the id mismatch */
    memset(c, 0, sizeof *c);
}

/* OpenAL Soft 1.15 (the OpenAL32 LWJGL 2.9.4 ships) on a stereo device without HRTF, CalcSourceParams for a mono
 * source: the position is taken into the listener's frame (the AT/UP matrix), normalised, and panned by its azimuth
 * between the two speakers, which sit at -90 and +90 degrees (ComputeAngleGains: sqrt(1 - a) and sqrt(a) of the
 * dry gain times the horizontal part of the direction); what the direction has vertically, (1 - DirGain), is spread
 * over both channels as the ambient gain sqrt(1/2). A source on the listener is the ambient gain alone. Every
 * mono source is placed, AttenuationType.NONE included - paulscode only sets its rolloff to 0, the source is not
 * listener-relative - so a UI click at (0, 0, 0) leans towards the world origin as it does in vanilla. */
static void openal_pan(const Channel *c, float g, float *gl, float *gr) {
    const float *n0 = S.lat, *v0 = S.lup;
    float nl = sqrtf(n0[0] * n0[0] + n0[1] * n0[1] + n0[2] * n0[2]);
    float vl = sqrtf(v0[0] * v0[0] + v0[1] * v0[1] + v0[2] * v0[2]);
    float N[3] = {0.0f, 0.0f, -1.0f}, V[3] = {0.0f, 1.0f, 0.0f}, U[3];
    if (nl > 0.0f) { N[0] = n0[0] / nl; N[1] = n0[1] / nl; N[2] = n0[2] / nl; }
    if (vl > 0.0f) { V[0] = v0[0] / vl; V[1] = v0[1] / vl; V[2] = v0[2] / vl; }
    U[0] = N[1] * V[2] - N[2] * V[1];                      /* aluCrossproduct(N, V, U), then aluNormalize(U) */
    U[1] = N[2] * V[0] - N[0] * V[2];
    U[2] = N[0] * V[1] - N[1] * V[0];
    float ul = sqrtf(U[0] * U[0] + U[1] * U[1] + U[2] * U[2]);
    if (ul > 0.0f) { U[0] /= ul; U[1] /= ul; U[2] /= ul; }
    float dx = (float)c->x - S.lx, dy = (float)c->y - S.ly, dz = (float)c->z - S.lz;
    float px = dx * U[0] + dy * U[1] + dz * U[2];          /* listener space: x right, y up, z backwards */
    float py = dx * V[0] + dy * V[1] + dz * V[2];
    float pz = -(dx * N[0] + dy * N[1] + dz * N[2]);
    float dist = sqrtf(px * px + py * py + pz * pz);
    float dir_gain = 0.0f, l = 0.0f, r = 0.0f;
    if (dist > 1.192092896e-07f) {                         /* FLT_EPSILON */
        px /= dist;
        pz /= dist;
        dir_gain = sqrtf(px * px + pz * pz);
        const float left = -(float)M_PI / 2.0f, right = (float)M_PI / 2.0f, two_pi = 2.0f * (float)M_PI;
        float angle = atan2f(px, -pz), a, in = g * dir_gain;
        if (angle >= left && angle < right) {              /* between speaker 0 (left) and speaker 1 (right) */
            a = (angle - left) / (right - left);
            l = sqrtf(1.0f - a) * in;
            r = sqrtf(a) * in;
        } else {                                           /* between the last speaker and the first, behind */
            if (angle < left) angle += two_pi;
            a = (angle - right) / (two_pi + left - right);
            r = sqrtf(1.0f - a) * in;
            l = sqrtf(a) * in;
        }
    }
    float ambient = g * sqrtf(1.0f / 2.0f) * (1.0f - dir_gain);
    *gl = l > ambient ? l : ambient;
    *gr = r > ambient ? r : ambient;
}

static void compute_gains(Channel *c) {
    float cat = c->category == SC_MASTER ? 1.0f : category_level(c->category);
    float g = snd_clampf(c->volume * cat, 0.0f, 1.0f) * category_level(SC_MASTER);
    float gl, gr;
    if (c->positional) {
        /* paulscode's ATTENUATION_LINEAR is computed by paulscode itself (SourceLWJGLOpenAL.calculateDistance and
         * calculateGain): gain = 1 - distance / distOrRoll, clamped, with OpenAL's own rolloff set to 0 */
        double dx = (double)((float)c->x - S.lx), dy = (double)((float)c->y - S.ly), dz = (double)((float)c->z - S.lz);
        float dist = (float)sqrt(dx * dx + dy * dy + dz * dz);
        float att = dist <= 0.0f ? 1.0f : dist >= c->att_dist ? 0.0f : 1.0f - dist / c->att_dist;
        g *= snd_clampf(att, 0.0f, 1.0f);
    }
    if (c->src_channels == 2) gl = gr = g;                 /* OpenAL never places a multi-channel buffer */
    else openal_pan(c, g, &gl, &gr);
    c->gl = gl;
    c->gr = gr;
    if (!c->gains_started) { c->cur_gl = gl; c->cur_gr = gr; }
}

/* paulscode Library.getNextChannel: from the round-robin position, the first channel whose source is not playing (a
 * finished or a paused one); when all are playing, the channel at the position is taken over (no Minecraft sound has
 * priority). The position moves past the channel handed out. */
static int next_channel[2];

static Channel *channel_alloc(int stream) {
    /* UltraFPS "Sound Channels": the normal sources are the first n of the 28 (all 28 when it is off) */
    int lo = stream ? MAX_NORMAL : 0, n = stream ? MAX_STREAM : ultra_sound_channels(MAX_NORMAL);
    int *next = &next_channel[stream ? 1 : 0];
    if (*next >= n) *next = 0;
    int k = *next;
    for (int i = 0; i < n; i++) {
        Channel *c = &S.ch[lo + k];
        if (!c->active || c->paused) {
            *next = (k + 1) % n;
            channel_release(c);
            return c;
        }
        k = (k + 1) % n;
    }
    k = *next;
    *next = (k + 1) % n;
    channel_release(&S.ch[lo + k]);
    return &S.ch[lo + k];
}

/* ---- SoundManager.playingSounds (lock held) ---- */

static Channel *find_handle(uint32_t id) {
    if (!id) return NULL;
    for (int i = 0; i < MAX_CHANNELS; i++) if (S.ch[i].active && S.ch[i].id == id) return &S.ch[i];
    return NULL;
}

static Entry *entry_find(uint32_t id) {
    for (int i = 0; id && i < S.n_entries; i++) if (S.entries[i].id == id) return &S.entries[i];
    return NULL;
}

/* SoundManager.playSound, after sndSystem.play: playingSoundsStopTime.put(id, playTime + 20), playingSounds.put */
static void entry_add(const Channel *c) {
    if (S.n_entries == S.cap_entries) {
        S.cap_entries = S.cap_entries ? S.cap_entries * 2 : 64;
        S.entries = xrealloc(S.entries, (size_t)S.cap_entries * sizeof *S.entries);
    }
    Entry *e = &S.entries[S.n_entries++];
    memset(e, 0, sizeof *e);
    e->id = c->id;
    e->stop_time = S.play_ticks + 20;
    e->src = *c;
}

/* paulscode's SoundSystem.playing(source): attached to a channel, not paused and not stopped */
static int source_playing(uint32_t id) {
    Channel *c = find_handle(id);
    return c && !c->paused;
}

/* SoundManager.stopAllSounds: every source stopped, playingSounds, delayedSounds and tickableSounds cleared */
static void stop_all_locked(void) {
    for (int i = 0; i < MAX_CHANNELS; i++) channel_release(&S.ch[i]);
    S.n_entries = 0;
    memset(S.delayed, 0, sizeof S.delayed);
}

static Pcm *pcm_find(const char *ns, const char *path) {
    char key[200];
    snprintf(key, sizeof key, "%s:%s", ns, path);
    Pcm *p = strmap_get(&S.pcm, key);
    if (!p) {
        p = xcalloc(1, sizeof *p);
        snprintf(p->ns, sizeof p->ns, "%s", ns);
        snprintf(p->path, sizeof p->path, "%s", path);
        strmap_put(&S.pcm, key, p);
    }
    return p;
}

static Pcm *pcm_get(const char *ns, const char *path) {
    Pcm *p = pcm_find(ns, path);
    static uint64_t use_clock;
    p->last_use = ++use_clock;
    return p;
}

/* UltraFPS "Sound Cache" (lock held, game thread): vanilla keeps every sound it has decoded for the rest of the
 * session (paulscode's buffer map is only cleared by a reload), which a long session grows to tens of megabytes.
 * With a cap, the least recently started sounds are dropped back to "not loaded" until the decoded total fits; one
 * that a channel is playing, or that the playing-sounds list may restart, is never dropped. A dropped sound is
 * decoded again the next time it is played, as on its first play. */
/* a sound not decoded yet goes to the end of the loader's queue (lock held) */
static void pcm_enqueue(Pcm *p) {
    if (p->state != PCM_NEW) return;
    p->qnext = NULL;
    if (S.q_last) S.q_last->qnext = p;
    else S.q_first = p;
    S.q_last = p;
    p->state = PCM_QUEUED;
}

/* the cap in force: UltraFPS "Sound Cache" or the low memory profile's (memprofile.h), the smaller when both */
static long long pcm_cache_cap(void) {
    long long u = ultra_sound_cache_bytes(), m = memp_sound_cache_bytes();
    return u <= 0 ? m : m <= 0 ? u : u < m ? u : m;
}

/* the decoded sounds' bytes (lock held) */
static long long pcm_total(void) {
    long long total = 0;
    for (uint32_t i = 0; i < S.pcm.cap; i++) {
        if (!S.pcm.keys[i]) continue;
        Pcm *p = S.pcm.vals[i];
        if (p->state == PCM_READY && p->data) total += (long long)p->frames * p->channels * 2;
    }
    return total;
}

/* drops the least recently started sounds until the decoded ones come to `cap` bytes at most (lock held) */
static void pcm_trim_to(long long cap) {
    long long total = pcm_total();
    while (total > cap) {
        Pcm *lru = NULL;
        for (uint32_t i = 0; i < S.pcm.cap; i++) {
            if (!S.pcm.keys[i]) continue;
            Pcm *p = S.pcm.vals[i];
            if (p->state != PCM_READY || !p->data || (lru && p->last_use >= lru->last_use)) continue;
            int busy = 0;
            for (int c = 0; c < MAX_CHANNELS && !busy; c++) busy = S.ch[c].active && S.ch[c].pcm == p;
            for (int e = 0; e < S.n_entries && !busy; e++) busy = S.entries[e].src.pcm == p;
            if (!busy) lru = p;
        }
        if (!lru) break;
        total -= (long long)lru->frames * lru->channels * 2;
        free(lru->data);
        lru->data = NULL;
        lru->frames = 0;
        lru->state = PCM_NEW;
    }
}

static void pcm_trim(void) {
    long long cap = pcm_cache_cap();
    if (cap > 0) pcm_trim_to(cap);
}

/* The high memory profile (memprofile.h), each client tick with the lock held: every sound in the registry decoded
 * ahead of its first play, so that no first play waits the 5-15 ms its Ogg takes to decode - vanilla's paulscode
 * loads a sound on its first play, as the other profiles do. The work goes to the loader thread two files a tick,
 * only while its queue is empty, so that a sound being played never waits behind more than two of these, and only
 * on ticks when no section build is waiting (sound_decode_ahead_allow) - the meshes come first, and the
 * loader runs at the game's priority, above the batcher threads. The whole vanilla set (about a thousand files,
 * 12 MB of Ogg, some 100 MB decoded) takes the loader five seconds or so once the world is meshed. It stops
 * while the machine has no memory to spare and, under pressure, gives back the sounds started least recently first
 * (the ones decoded ahead and never played before any other). What is decoded is what a first play would have
 * decoded, so nothing that is heard changes but when. Not under a cache cap (UltraFPS's Sound Cache), which would
 * only drop again what this decodes. Streamed sounds (music, records) are not decoded ahead: they never are. */
static int g_ahead_allowed;   /* sound_decode_ahead_allow: kept apart from S, which a restart clears */

void sound_decode_ahead_allow(int allowed) { g_ahead_allowed = allowed; }

static void pcm_ahead(void) {
    if (!memp_sound_decode_ahead() || pcm_cache_cap() > 0) return;
    long long total = pcm_total(), room = memp_cache_room(MEMP_CACHE_SOUNDS, total);
    if (room < 0) { pcm_trim_to(total + room); return; }
    if (!S.ahead) {
        int cap = 0;
        for (uint32_t i = 0; i < S.events.cap; i++) {
            if (!S.events.keys[i]) continue;
            const SoundEvt *ev = S.events.vals[i];
            for (int k = 0; k < ev->count; k++) {
                const SoundDef *d = &ev->defs[k];
                if (d->is_event || d->stream) continue;
                char ns[32], path[160];
                split_sound_location(d->name, ns, sizeof ns, path, sizeof path);
                Pcm *p = pcm_find(ns, path);
                if (p->state != PCM_NEW) continue;
                int dup = 0;   /* a file several events name is listed once */
                for (int j = 0; j < S.ahead_n && !dup; j++) dup = S.ahead[j] == p;
                if (dup) continue;
                if (S.ahead_n == cap) { cap = cap ? cap * 2 : 1024; S.ahead = xrealloc(S.ahead, sizeof *S.ahead * (size_t)cap); }
                S.ahead[S.ahead_n++] = p;
            }
        }
        if (!S.ahead) S.ahead = xmalloc(sizeof *S.ahead);   /* an empty registry: asked once */
    }
    if (room == 0 || S.q_first || !g_ahead_allowed) return;
    for (int queued = 0; queued < 2 && S.ahead_pos < S.ahead_n; ) {
        Pcm *p = S.ahead[S.ahead_pos++];
        if (p->state == PCM_NEW) { pcm_enqueue(p); queued++; }
    }
}

/* ------------------------------------------------------------------------------------------------ */
/* loader thread                                                                                    */

static void loader_main(void *arg) {
    (void)arg;
    while (!S.quit) {
        int did = 0;
        Pcm *p = NULL;
        audio_mutex_lock(S.lock);
        if (S.q_first) {
            p = S.q_first;
            S.q_first = p->qnext;
            if (!S.q_first) S.q_last = NULL;
            p->qnext = NULL;
        }
        audio_mutex_unlock(S.lock);
        if (p) {
            size_t len;
            double t0 = audio_time_seconds();
            uint8_t *data = assets_load(p->ns, p->path, &len);
            int ch = 0, rate = 0;
            int64_t frames = 0;
            int16_t *pcm = data ? vorbis_decode_s16(data, len, &ch, &rate, &frames) : NULL;
            free(data);
            double took = audio_time_seconds() - t0;
            if (!pcm) log_warn("sound: unable to decode %s:%s", p->ns, p->path);
            audio_mutex_lock(S.lock);
            p->data = pcm;
            p->channels = ch;
            p->rate = rate;
            p->frames = frames;
            p->state = pcm && frames > 0 && rate > 0 && ch > 0 ? PCM_READY : PCM_FAILED;
            S.decodes++;
            S.decode_seconds += took;
            audio_mutex_unlock(S.lock);
            did = 1;
        }

        int idx = -1;
        uint32_t id = 0;
        char ns[32], path[160];
        audio_mutex_lock(S.lock);
        for (int i = MAX_NORMAL; i < MAX_CHANNELS; i++) {
            Channel *c = &S.ch[i];
            if (c->active && c->stream && c->stream_state == STREAM_NEED_OPEN) {
                c->stream_state = STREAM_OPENING;
                idx = i; id = c->id;
                memcpy(ns, c->ns, sizeof ns);
                memcpy(path, c->path, sizeof path);
                break;
            }
        }
        audio_mutex_unlock(S.lock);
        if (idx >= 0) {
            size_t len;
            uint8_t *data = assets_load(ns, path, &len);
            VorbisFile *vf = data ? vorbis_open(data, len, 1, NULL) : NULL;   /* takes ownership of data */
            if (!vf) log_warn("sound: unable to open stream %s:%s", ns, path);
            audio_mutex_lock(S.lock);
            Channel *c = &S.ch[idx];
            if (c->active && c->id == id && c->stream_state == STREAM_OPENING) {
                if (vf) {
                    c->vf = vf;
                    c->src_channels = vorbis_channels(vf);
                    c->src_rate = vorbis_sample_rate(vf);
                    c->stream_state = STREAM_OPEN;
                    compute_gains(c);
                    vf = NULL;
                } else c->stream_state = STREAM_FAILED;
            }
            audio_mutex_unlock(S.lock);
            if (vf) vorbis_close(vf);
            did = 1;
        }
        if (!did) audio_sleep_ms(4);
    }
}

/* ------------------------------------------------------------------------------------------------ */
/* mixer (audio thread)                                                                             */

/* makes sure a stream channel's buffer holds source frames up to `need_end`; returns 0 on failure */
static void stream_fill(Channel *c, int64_t need_end) {
    int ch = c->src_channels;
    int64_t drop = (int64_t)c->pos - c->sbase;
    if (drop > c->slen) drop = c->slen;
    if (drop > 0) {
        memmove(c->sbuf, c->sbuf + drop * ch, (size_t)(c->slen - drop) * (size_t)ch * sizeof(int16_t));
        c->sbase += drop;
        c->slen -= (int)drop;
    }
    while (!c->seof && c->sbase + c->slen < need_end) {
        int want = (int)(need_end - (c->sbase + c->slen)) + 2048;
        if (c->slen + want > c->sbuf_cap) {
            int cap = c->slen + want;
            int16_t *nb = realloc(c->sbuf, (size_t)cap * (size_t)ch * sizeof(int16_t));
            if (!nb) { c->seof = 1; break; }
            c->sbuf = nb;
            c->sbuf_cap = cap;
        }
        int got = vorbis_read_s16(c->vf, c->sbuf + (size_t)c->slen * (size_t)ch, c->sbuf_cap - c->slen);
        if (got <= 0 && c->loop) {   /* a looping stream continues from its first packet without a gap */
            vorbis_rewind(c->vf);
            got = vorbis_read_s16(c->vf, c->sbuf + (size_t)c->slen * (size_t)ch, c->sbuf_cap - c->slen);
        }
        if (got <= 0) { c->seof = 1; break; }
        c->slen += got;
    }
}

/* mixes `frames` frames into acc; returns 0 when the channel has finished */
static int mix_channel(Channel *c, float *acc, int frames) {
    const int16_t *d;
    int64_t base, avail;
    int eof, ch, rate;
    if (c->stream) {
        if (c->stream_state == STREAM_FAILED) return 0;
        if (c->stream_state != STREAM_OPEN) return 1;         /* still loading */
        ch = c->src_channels; rate = c->src_rate;
        if (ch < 1 || rate < 1) return 0;
        double step = (double)rate / AUDIO_RATE * c->pitch;
        stream_fill(c, (int64_t)(c->pos + step * frames) + 2);
        d = c->sbuf; base = c->sbase; avail = c->slen; eof = c->seof;
    } else {
        Pcm *p = c->pcm;
        if (!p || p->state == PCM_FAILED) return 0;
        if (p->state != PCM_READY) return 1;
        c->src_channels = ch = p->channels;
        rate = p->rate;
        if (ch != 1 && ch != 2) return 0;
        d = p->data; base = 0; avail = p->frames; eof = 1;
    }
    if (!c->gains_started) { compute_gains(c); c->gains_started = 1; }
    double step = (double)rate / AUDIO_RATE * c->pitch;
    const float k = 1.0f / 32768.0f;
    float gl = c->cur_gl, gr = c->cur_gr;
    float dgl = (c->gl - gl) / (float)frames, dgr = (c->gr - gr) / (float)frames;
    double pos = c->pos;
    int alive = 1;
    int nch = ch == 2 ? 2 : 1;
    int pcm_loop = c->loop && !c->stream && avail > 0;   /* a looping buffer wraps to its first frame */
    for (int i = 0; i < frames; i++) {
        int64_t ip = (int64_t)pos;
        int64_t rel = ip - base;
        if (pcm_loop && rel >= avail) {
            pos -= (double)avail * (double)(rel / avail);
            ip = (int64_t)pos;
            rel = ip - base;
        }
        if (rel >= avail || rel < 0) {
            if (eof) alive = 0;
            break;
        }
        float fr = (float)(pos - (double)ip);
        int has_next = rel + 1 < avail;
        int64_t nx = has_next ? rel + 1 : pcm_loop ? 0 : rel;   /* interpolate across the loop seam */
        if (nch == 1) {
            float s0 = d[rel], s1 = d[nx];
            float s = (s0 + (s1 - s0) * fr) * k;
            acc[i * 2] += s * gl;
            acc[i * 2 + 1] += s * gr;
        } else {
            float l0 = d[rel * 2], r0 = d[rel * 2 + 1];
            float l1 = d[nx * 2], r1 = d[nx * 2 + 1];
            acc[i * 2] += (l0 + (l1 - l0) * fr) * k * gl;
            acc[i * 2 + 1] += (r0 + (r1 - r0) * fr) * k * gr;
        }
        pos += step;
        gl += dgl;
        gr += dgr;
    }
    c->pos = pos;
    c->cur_gl = c->gl;
    c->cur_gr = c->gr;
    if (alive && !pcm_loop && (int64_t)pos - base >= avail && eof) alive = 0;
    return alive;
}

/* The streams' decoding for the next n frames, done before the mix with the lock released: under the lock each open
 * stream that will play has its decoder state (vf, sbuf and where it stands) moved into a job and the channel marked
 * `filling`; the decoding runs on the job; under the lock again the state goes back - unless the game thread
 * released the channel meanwhile (channel_release found vf and sbuf already gone), in which case it is freed here.
 * mix_channel's own stream_fill then finds the frames there and decodes nothing, so the samples are the ones a
 * decode under the lock would give. */
typedef struct { int idx; uint32_t id; int64_t need_end; Channel c; } StreamJob;

static void prefill_streams(int n) {
    StreamJob jobs[MAX_STREAM];
    int nj = 0;
    audio_mutex_lock(S.lock);
    for (int i = MAX_NORMAL; i < MAX_CHANNELS && nj < MAX_STREAM; i++) {
        Channel *c = &S.ch[i];
        if (!c->active || c->paused || !c->stream || c->stream_state != STREAM_OPEN || c->filling) continue;
        if (c->src_channels < 1 || c->src_rate < 1 || !c->vf) continue;
        StreamJob *j = &jobs[nj++];
        double step = (double)c->src_rate / AUDIO_RATE * c->pitch;
        j->idx = i;
        j->id = c->id;
        j->need_end = (int64_t)(c->pos + step * n) + 2;   /* as mix_channel asks */
        j->c = *c;
        c->vf = NULL;
        c->sbuf = NULL;
        c->sbuf_cap = 0;
        c->filling = 1;
    }
    audio_mutex_unlock(S.lock);
    if (!nj) return;
    for (int k = 0; k < nj; k++) stream_fill(&jobs[k].c, jobs[k].need_end);
    audio_mutex_lock(S.lock);
    for (int k = 0; k < nj; k++) {
        StreamJob *j = &jobs[k];
        Channel *c = &S.ch[j->idx];
        if (c->active && c->id == j->id && c->filling) {
            c->vf = j->c.vf;
            c->sbuf = j->c.sbuf;
            c->sbuf_cap = j->c.sbuf_cap;
            c->sbase = j->c.sbase;
            c->slen = j->c.slen;
            c->seof = j->c.seof;
            c->filling = 0;
        } else {   /* stopped (or the slot taken over) while it decoded */
            if (j->c.vf) vorbis_close(j->c.vf);
            free(j->c.sbuf);
        }
    }
    audio_mutex_unlock(S.lock);
}

static void mix_callback(void *user, int16_t *out, int frames) {
    (void)user;
    while (frames > 0) {
        int n = frames > MIX_CHUNK ? MIX_CHUNK : frames;
        float *acc = S.mixbuf;
        memset(acc, 0, (size_t)n * 2 * sizeof(float));
        prefill_streams(n);
        audio_mutex_lock(S.lock);
        for (int i = 0; i < MAX_CHANNELS; i++) {
            Channel *c = &S.ch[i];
            if (!c->active || c->paused) continue;
            if (!mix_channel(c, acc, n)) channel_release(c);
        }
        audio_mutex_unlock(S.lock);
        /* to 16 bits: nearest (ties to even), clamped, NaN to 0 - a vector kernel of src/simd.c */
        simd_mix_s16(acc, out, n * 2);
        out += n * 2;
        frames -= n;
    }
}

/* ------------------------------------------------------------------------------------------------ */
/* public API                                                                                       */

/* Opening the output device is a wait on the operating system, not work: tens of milliseconds on a desktop, and
 * seconds - measured at 4 to 13 - through a remote desktop session's "Remote Audio". On Windows it is done on a
 * thread of its own while the rest of the start-up goes on, which is also vanilla's shape: SoundManager starts its
 * sound system on the "Sound Library Loader" thread and skips every sound asked for before it is up
 * (SoundManager.loaded) - here the play functions skip them while S.device is 0. Elsewhere the device is opened in
 * line, because the sandbox (sandbox.c) is locked down right after start-up and a late open could be refused. */
#ifdef _WIN32
#define SOUND_OPEN_ASYNC 1
#else
#define SOUND_OPEN_ASYNC 0
#endif
static AudioThread *g_opener;

static void opener_main(void *arg) {
    (void)arg;
    if (!audio_device_open(AUDIO_RATE, mix_callback, NULL)) {
        log_warn("sound: no audio output device available, sound disabled");
        return;
    }
    sc_atomic_store_n(&S.device, 1, SC_ATOMIC_SEQ_CST);
    log_info("sound: engine started (%d Hz stereo)", AUDIO_RATE);
}

/* paulscode's default ListenerData: at the origin, facing -Z with +Y up (a new SoundSystem, before any setListener) */
static void listener_default(void) {
    S.lx = S.ly = S.lz = 0.0f;
    S.lat[0] = 0.0f; S.lat[1] = 0.0f; S.lat[2] = -1.0f;
    S.lup[0] = 0.0f; S.lup[1] = 1.0f; S.lup[2] = 0.0f;
}

static int sound_init_common(int offline) {
    if (S.inited) return S.device != 0;
    memset(&S, 0, sizeof S);
    next_channel[0] = next_channel[1] = 0;
    S.rng = (uint32_t)(audio_time_seconds() * 1000003.0) | 1u;
    S.next_id = 1;
    S.time_until_next_music = 100;
    S.music_type = -1;
    listener_default();
    for (int i = 0; i < SC_COUNT; i++) S.last_level[i] = category_level(i);
    if (!load_sounds_json()) {
        log_warn("sound: no sound events loaded, sound disabled");
        return 0;
    }
    S.inited = 1;
    S.lock = audio_mutex_create();
    S.mixbuf = malloc(MIX_CHUNK * 2 * sizeof(float));
    if (!S.lock || !S.mixbuf) { log_warn("sound: out of memory, sound disabled"); return 0; }
    S.loader = audio_thread_start(loader_main, NULL);
    if (!S.loader) { log_warn("sound: could not start loader thread, sound disabled"); return 0; }
    if (offline) {
        S.device = 2;
        log_info("sound: engine started offline (mix pulled with sound_mix_offline)");
        return 1;
    }
    if (SOUND_OPEN_ASYNC && (g_opener = audio_thread_start(opener_main, NULL)) != NULL) return 1;
    if (!audio_device_open(AUDIO_RATE, mix_callback, NULL)) {
        log_warn("sound: no audio output device available, sound disabled");
        S.quit = 1;
        audio_thread_join(S.loader);
        S.loader = NULL;
        return 0;
    }
    S.device = 1;
    log_info("sound: engine started (%d Hz stereo)", AUDIO_RATE);
    return 1;
}

int sound_init(const char *root) {
    (void)root;   /* resources come through assets.c, which the game initialises first */
    return sound_init_common(0);
}

int sound_init_offline(void) { return sound_init_common(1); }

void sound_mix_offline(int16_t *out, int frames) {
    if (S.device == 2) mix_callback(NULL, out, frames);
    else memset(out, 0, (size_t)frames * 4);
}

int sound_loader_pending(void) {
    if (!S.inited || !S.lock) return 0;
    int n = 0;
    audio_mutex_lock(S.lock);
    for (int i = 0; i < MAX_CHANNELS; i++) {
        Channel *c = &S.ch[i];
        if (!c->active) continue;
        if (c->stream) n += c->stream_state == STREAM_NEED_OPEN || c->stream_state == STREAM_OPENING;
        else if (c->pcm && (c->pcm->state == PCM_NEW || c->pcm->state == PCM_QUEUED)) n++;
    }
    audio_mutex_unlock(S.lock);
    return n;
}

int sound_available(void) { return S.inited && S.device == 1; }

void sound_cache_stats(long long *bytes, int *plays, int *cold_plays, int *decodes, double *decode_seconds) {
    *bytes = 0;
    *plays = *cold_plays = *decodes = 0;
    *decode_seconds = 0.0;
    if (!S.inited || !S.lock) return;
    audio_mutex_lock(S.lock);
    *bytes = pcm_total();
    *plays = S.plays;
    *cold_plays = S.cold_plays;
    *decodes = S.decodes;
    *decode_seconds = S.decode_seconds;
    audio_mutex_unlock(S.lock);
}

static void free_registry(void) {
    for (uint32_t i = 0; i < S.events.cap; i++) {
        if (!S.events.keys[i]) continue;
        SoundEvt *ev = S.events.vals[i];
        for (int k = 0; k < ev->count; k++) free(ev->defs[k].name);
        free(ev->defs);
        free(ev->subtitle);
        free(ev);
    }
    strmap_free(&S.events);
    for (uint32_t i = 0; i < S.pcm.cap; i++) {
        if (!S.pcm.keys[i]) continue;
        Pcm *p = S.pcm.vals[i];
        free(p->data);
        free(p);
    }
    strmap_free(&S.pcm);
}

/* SoundHandler.onResourceManagerReload + SoundManager.reloadSoundSystem (resource packs changed): every sound stops,
 * the decoded sounds are dropped and sounds.json is read again from the new resource stack. The loader thread is
 * stopped meanwhile so nothing it holds is freed under it. */
void sound_reload(void) {
    if (!S.inited || !S.lock) return;
    S.quit = 1;
    if (S.loader) audio_thread_join(S.loader);
    S.loader = NULL;
    audio_mutex_lock(S.lock);
    stop_all_locked();
    listener_default();   /* SoundManager.reloadSoundSystem: a new SoundSystem */
    S.q_first = S.q_last = NULL;
    free_registry();
    free(S.ahead);   /* its sounds went with the registry: listed again from the new one */
    S.ahead = NULL;
    S.ahead_n = S.ahead_pos = 0;   /* MusicTicker notices on its next update that the current music stopped */
    audio_mutex_unlock(S.lock);
    load_sounds_json();
    S.quit = 0;
    S.loader = audio_thread_start(loader_main, NULL);
    if (!S.loader) log_warn("sound: could not restart the loader thread");
}

void sound_shutdown(void) {
    if (g_opener) { audio_thread_join(g_opener); g_opener = NULL; }
    if (!S.inited) return;
    if (S.device == 1) audio_device_close();
    S.device = 0;
    S.quit = 1;
    if (S.loader) audio_thread_join(S.loader);
    S.loader = NULL;
    for (int i = 0; i < MAX_CHANNELS; i++) channel_release(&S.ch[i]);
    free(S.entries);
    free(S.ahead);
    free_registry();
    strmap_free(&S.warned);
    audio_mutex_destroy(S.lock);
    free(S.mixbuf);
    memset(&S, 0, sizeof S);
}

/* ISoundEventListener registrations (SoundManager.listeners); called on the game thread */
#define MAX_LISTENERS 4
static struct { SoundPlayListener fn; void *ctx; } g_listeners[MAX_LISTENERS];

void sound_add_listener(SoundPlayListener fn, void *ctx) {
    for (int i = 0; i < MAX_LISTENERS; i++) if (g_listeners[i].fn == fn && g_listeners[i].ctx == ctx) return;
    for (int i = 0; i < MAX_LISTENERS; i++)
        if (!g_listeners[i].fn) { g_listeners[i].fn = fn; g_listeners[i].ctx = ctx; return; }
}

void sound_remove_listener(SoundPlayListener fn, void *ctx) {
    for (int i = 0; i < MAX_LISTENERS; i++)
        if (g_listeners[i].fn == fn && g_listeners[i].ctx == ctx) { g_listeners[i].fn = NULL; g_listeners[i].ctx = NULL; }
}

/* Forge's PlaySoundEvent (ForgeHooksClient.playSound, SoundManager.playSound's first line): 0 for silence, and another
 * sound event in *replacement (malloc'd) for a listener's own; NULL without mods */
int (*g_sound_play_hook)(const char *event, int category, float volume, float pitch, double x, double y, double z,
                         char **replacement);
/* [luaevents] a sound has started on a channel (mods.h; NULL without mods) */
void (*g_sound_source_hook)(const char *event, int category, double x, double y, double z, int stream);

static uint32_t play_sound(const char *event, int category, float x, float y, float z, float volume, float pitch, int attenuate, int loop) {
    if (!S.inited || !event) return 0;
    if (g_sound_play_hook) {
        char *other = NULL;
        if (!g_sound_play_hook(event, category, volume, pitch, x, y, z, &other)) { free(other); return 0; }
        if (other) {
            uint32_t r = other[0] && strcmp(other, event) ? play_sound(other, category, x, y, z, volume, pitch, attenuate, loop) : 0;
            int same = !strcmp(other, event);
            free(other);
            if (!same) return r;
        }
    }
    /* SC_SOUNDLOG=1: one log line per sound started, for finding a sound that plays twice or not at all */
    static int trace = -1;
    if (trace < 0) trace = getenv("SC_SOUNDLOG") != NULL;
    if (trace) log_info("sound: %s at %.1f %.1f %.1f vol %.2f pitch %.2f", event, (double)x, (double)y, (double)z, (double)volume, (double)pitch);
    const char *name = strip_ns(event);
    SoundEvt *ev = strmap_get(&S.events, name);
    if (!ev) {
        if (!strmap_get(&S.warned, name)) { strmap_put(&S.warned, name, (void *)1); log_warn("sound: unable to play unknown soundEvent: %s", name); }
        return 0;
    }
    /* SoundManager.playSound: listeners hear every known event, before the volume checks (the registry is loaded
     * even without an output device, so subtitles work on a machine without audio) */
    for (int i = 0; i < MAX_LISTENERS; i++)
        if (g_listeners[i].fn) g_listeners[i].fn(g_listeners[i].ctx, name, ev->subtitle, x, y, z, volume, attenuate);
    if (!S.device) return 0;
    if (category_level(SC_MASTER) <= 0.0f) return 0;
    Picked pk;
    if (!pick_sound(ev, 0, &pk)) {
        if (!strmap_get(&S.warned, name)) { strmap_put(&S.warned, name, (void *)1); log_warn("sound: unable to play empty soundEvent: %s", name); }
        return 0;
    }
    float v = volume * pk.volume;
    float cat = category == SC_MASTER ? 1.0f : category_level(category);
    if (snd_clampf(v * cat, 0.0f, 1.0f) <= 0.0f) return 0;     /* "Skipped playing sound, volume was zero" */
    float dist = (v > 1.0f ? 16.0f * v : 16.0f);   /* SoundManager.playSound: 16, times the volume above 1 */
    char ns[32], path[160];
    split_sound_location(pk.leaf->name, ns, sizeof ns, path, sizeof path);

    audio_mutex_lock(S.lock);
    Pcm *pcm = NULL;
    if (!pk.stream) {
        pcm = pcm_get(ns, path);
        S.plays++;
        S.cold_plays += pcm->state == PCM_NEW || pcm->state == PCM_QUEUED;
        pcm_enqueue(pcm);   /* paulscode loads it on first play; the channel waits for it, never dropped */
        if (pcm->state == PCM_FAILED) { audio_mutex_unlock(S.lock); return 0; }
    }
    Channel *c = channel_alloc(pk.stream);
    memset(c, 0, sizeof *c);
    c->active = 1;
    c->id = S.next_id++;
    if (!S.next_id) S.next_id = 1;
    c->seq = S.next_seq++;
    snprintf(c->event, sizeof c->event, "%s", name);
    c->category = category;
    c->positional = attenuate ? 1 : 0;
    c->x = x; c->y = y; c->z = z;
    c->volume = v;
    c->pitch = snd_clampf(pitch * pk.pitch, 0.5f, 2.0f);
    c->vol_factor = pk.volume;
    c->pitch_factor = pk.pitch;
    c->att_dist = dist;
    c->stream = pk.stream;
    c->pcm = pcm;
    snprintf(c->ns, sizeof c->ns, "%s", ns);
    snprintf(c->path, sizeof c->path, "%s", path);
    c->stream_state = STREAM_NEED_OPEN;
    c->src_channels = pcm && pcm->state == PCM_READY ? pcm->channels : 1;
    c->loop = loop;
    compute_gains(c);
    uint32_t id = c->id;
    int stream = c->stream;
    entry_add(c);
    audio_mutex_unlock(S.lock);
    /* [luaevents] SoundManager.playSound, after sndSystem.play: PlaySoundSourceEvent / PlayStreamingSourceEvent */
    if (g_sound_source_hook) g_sound_source_hook(event, category, x, y, z, stream);
    return id;
}

/* SoundManager.playSound's call to its ISoundEventListeners (the subtitles), for a sound the Forge layer's own
 * SoundManager plays from a file it picked (a mod's ISound): the listeners hear a known event as they hear the
 * engine's own */
void sound_notify_listeners(const char *event, float x, float y, float z, float volume, int attenuate) {
    if (!S.inited || !event) return;
    const char *name = strip_ns(event);
    SoundEvt *ev = strmap_get(&S.events, name);
    if (!ev) return;
    for (int i = 0; i < MAX_LISTENERS; i++)
        if (g_listeners[i].fn) g_listeners[i].fn(g_listeners[i].ctx, name, ev->subtitle, x, y, z, volume, attenuate);
}

/* SoundHandler.getAccessor(event).cloneEntry(): one of the event's sounds as sounds.json names it ("ic2:machines/x"),
 * with its volume, pitch and whether it streams; 0 when the event is unknown or has none */
int sound_pick_file(const char *event, char *out, size_t n, float *volume, float *pitch, int *stream) {
    Picked pk;
    if (!S.inited || !event) return 0;
    SoundEvt *ev = strmap_get(&S.events, strip_ns(event));
    if (!ev || !pick_sound(ev, 0, &pk) || !pk.leaf) return 0;
    snprintf(out, n, "%s", pk.leaf->name);
    *volume = pk.volume;
    *pitch = pk.pitch;
    *stream = pk.stream;
    return 1;
}

/* a sound file itself, with no sounds.json event: what a mod that drives paulscode directly plays (IndustrialCraft's
 * machine loops). path is the file under the namespace's assets ("sounds/machines/macerator.ogg"). The channel is
 * made even at volume 0, so a source the mod fades in later is there to fade in. */
uint32_t sound_play_file(const char *ns, const char *path, int category, float x, float y, float z, float volume,
                         float pitch, int attenuate, int loop) {
    thread_guard_client_only("sound_play_file");
    static int trace = -1;
    if (trace < 0) trace = getenv("SC_SOUNDLOG") != NULL;
    if (trace) log_info("sound: file %s:%s at %.1f %.1f %.1f vol %.2f pitch %.2f%s", ns ? ns : "?", path ? path : "?", (double)x,
                        (double)y, (double)z, (double)volume, (double)pitch, loop ? " looping" : "");
    if (!S.inited || !S.device || !ns || !path || !*path) return 0;
    if (category_level(SC_MASTER) <= 0.0f) return 0;
    audio_mutex_lock(S.lock);
    Pcm *pcm = pcm_get(ns, path);
    pcm_enqueue(pcm);
    if (pcm->state == PCM_FAILED) { audio_mutex_unlock(S.lock); return 0; }
    Channel *c = channel_alloc(0);
    memset(c, 0, sizeof *c);
    c->active = 1;
    c->id = S.next_id++;
    if (!S.next_id) S.next_id = 1;
    c->seq = S.next_seq++;
    snprintf(c->event, sizeof c->event, "%s", path);
    c->category = category;
    c->positional = attenuate ? 1 : 0;
    c->x = x; c->y = y; c->z = z;
    c->volume = volume;
    c->pitch = snd_clampf(pitch, 0.5f, 2.0f);
    c->vol_factor = 1.0f;
    c->pitch_factor = 1.0f;
    c->att_dist = volume > 1.0f ? 16.0f * volume : 16.0f;
    c->pcm = pcm;
    snprintf(c->ns, sizeof c->ns, "%s", ns);
    snprintf(c->path, sizeof c->path, "%s", path);
    c->stream_state = STREAM_NEED_OPEN;
    c->src_channels = pcm->state == PCM_READY ? pcm->channels : 1;
    c->loop = loop;
    compute_gains(c);
    uint32_t id = c->id;
    audio_mutex_unlock(S.lock);
    return id;
}

uint32_t sound_play_ex(const char *event, int category, float x, float y, float z, float volume, float pitch, int attenuate) {
    thread_guard_client_only("sound_play_ex");
    return play_sound(event, category, x, y, z, volume, pitch, attenuate, 0);
}

uint32_t sound_play_loop(const char *event, int category, float x, float y, float z, float volume, float pitch, int attenuate) {
    thread_guard_client_only("sound_play_loop");
    return play_sound(event, category, x, y, z, volume, pitch, attenuate, 1);
}

void sound_play_at(const char *event, int category, float x, float y, float z, float volume, float pitch) {
    thread_guard_client_only("sound_play_at");
    sound_play_ex(event, category, x, y, z, volume, pitch, category != SC_MASTER);
}

void sound_stop_handle(uint32_t handle) {
    if (!S.inited || !S.lock) return;
    audio_mutex_lock(S.lock);
    Channel *c = find_handle(handle);
    if (c) channel_release(c);
    audio_mutex_unlock(S.lock);
}

/* paulscode's setPosition / setVolume / setPitch on a source, as SoundManager.updateAllSounds sends them for an
 * ITickableSound: volume and pitch are the ISound's own, times the picked Sound's sounds.json factors (ISound.getVolume /
 * getPitch), clamped by getClampedVolume / getClampedPitch. The entry's copy follows, so a restarted source starts
 * where the sound now is. (Lock held.) */
static void source_update_locked(uint32_t handle, float x, float y, float z, float volume, float pitch) {
    Channel *c = find_handle(handle);
    if (c) {
        c->x = x; c->y = y; c->z = z;
        c->volume = volume * c->vol_factor;
        c->pitch = snd_clampf(pitch * c->pitch_factor, 0.5f, 2.0f);
        compute_gains(c);
    }
    Entry *e = entry_find(handle);
    if (e) {
        e->src.x = x; e->src.y = y; e->src.z = z;
        e->src.volume = volume * e->src.vol_factor;
        e->src.pitch = snd_clampf(pitch * e->src.pitch_factor, 0.5f, 2.0f);
    }
}

void sound_update_handle(uint32_t handle, float x, float y, float z, float volume, float pitch) {
    if (!S.inited || !S.lock) return;
    audio_mutex_lock(S.lock);
    source_update_locked(handle, x, y, z, volume, pitch);
    audio_mutex_unlock(S.lock);
}

/* paulscode's SoundSystem.playing(source) */
int sound_is_playing(uint32_t handle) {
    if (!S.inited || !S.lock) return 0;
    audio_mutex_lock(S.lock);
    int r = find_handle(handle) != NULL;
    audio_mutex_unlock(S.lock);
    return r;
}

/* SoundManager.isSoundPlaying: the source is playing, or it is still in playingSounds although it has stopped, which
 * it is from its 20th tick until the next updateAllSounds removes it. A sound that stops sooner is "not playing" at
 * once. (MusicTicker asks this the tick after its music ends, and the answer is yes once more.) */
int sound_manager_is_playing(uint32_t handle) {
    if (!S.inited || !S.lock || !handle) return 0;
    audio_mutex_lock(S.lock);
    Entry *e = entry_find(handle);
    int r = e && (source_playing(handle) || e->stop_time <= S.play_ticks);
    audio_mutex_unlock(S.lock);
    return r;
}

/* SoundManager.playSound of an ITickableSound (a MovingSound): the sound starts from the ISound's fields as its
 * constructor left them, and from then on updateAllSounds calls update() every tick before it moves the source,
 * until isDonePlaying stops it or the source is found stopped and removed. One that playSound skips (volume 0) is
 * never added, and so never updated or started again. */
uint32_t sound_play_tickable(const char *event, int category, int attenuate, const SoundTickState *init,
                             SoundTickFn tick, const void *ctx, size_t ctx_size) {
    thread_guard_client_only("sound_play_tickable");
    if (ctx_size > SOUND_TICK_CTX) return 0;
    uint32_t id = play_sound(event, category, init->x, init->y, init->z, init->volume, init->pitch, attenuate, 1);
    if (!id) return 0;
    audio_mutex_lock(S.lock);
    Entry *e = entry_find(id);
    if (e) {
        e->tick = tick;
        e->st = *init;
        if (ctx_size) memcpy(e->ctx, ctx, ctx_size);
    }
    audio_mutex_unlock(S.lock);
    return id;
}

/* SoundManager.stop(name, category), what /stopsound and the jukebox use: with neither, stopAllSounds; otherwise
 * stopSound on every sound in playingSounds of that event and/or category (their entries stay until updateAllSounds) */
void sound_stop(const char *event, int category) {
    if (!S.inited || !S.lock) return;
    const char *name = event ? strip_ns(event) : "";
    audio_mutex_lock(S.lock);
    if (!*name && category < 0) stop_all_locked();
    for (int i = 0; i < S.n_entries; i++) {
        Entry *e = &S.entries[i];
        if (category >= 0 && e->src.category != category) continue;
        if (*name && strcmp(e->src.event, name) != 0) continue;
        Channel *c = find_handle(e->id);
        if (c) channel_release(c);
    }
    audio_mutex_unlock(S.lock);
}

/* SoundHandler.stopSounds -> SoundManager.stopAllSounds (Minecraft.loadWorld, a master volume of 0) */
void sound_stop_all(void) {
    if (!S.inited || !S.lock) return;
    audio_mutex_lock(S.lock);
    stop_all_locked();
    audio_mutex_unlock(S.lock);
}

void sound_set_music_context(int credits_screen, int end_boss) {
    S.credits_screen = credits_screen;
    S.end_boss = end_boss;
}

void sound_set_end_boss_music(int on) { S.end_boss = on != 0; }

/* ---- MusicTicker ---- */

enum { MUSIC_MENU, MUSIC_GAME, MUSIC_CREATIVE, MUSIC_CREDITS, MUSIC_NETHER, MUSIC_END_BOSS, MUSIC_END, MUSIC_MOD };

static struct { const char *event; int min_delay, max_delay; } MUSIC_TYPES[] = {
    {"music.menu", 20, 600},
    {"music.game", 12000, 24000},
    {"music.creative", 1200, 3600},
    {"music.credits", 0, 0},
    {"music.nether", 1200, 3600},
    {"music.dragon", 0, 0},
    {"music.end", 6000, 24000},
    {"", 0, 0},                     /* MUSIC_MOD: the mod dimension's own, filled in when it is entered */
};

/* WorldProvider.getMusicType of a mod dimension, asked once per dimension (EnumHelperClient.addMusicType) */
static int mod_music(int dim) {
    static int asked_dim = -100000, have;
    static char event[128];
    if (!g_sound_mod_music_hook || dim == 0 || dim == -1 || dim == 1) return 0;
    if (dim != asked_dim) {
        int mn = 0, mx = 0, r = g_sound_mod_music_hook(dim, event, (int)sizeof event, &mn, &mx);
        if (r < 0) return 0;          /* the client's world of that dimension is not there yet: ask again */
        asked_dim = dim;
        have = r > 0 && event[0];
        if (have) {
            MUSIC_TYPES[MUSIC_MOD].event = strip_ns(event);
            MUSIC_TYPES[MUSIC_MOD].min_delay = mn;
            MUSIC_TYPES[MUSIC_MOD].max_delay = mx > mn ? mx : mn;
        }
    }
    return have;
}

/* Minecraft.getAmbientMusicType, as Forge patched it: the provider's own music type first */
static int ambient_music_type(struct Entity *l) {
    if (S.credits_screen) return MUSIC_CREDITS;
    if (!l) return MUSIC_MENU;
    int dim = l->world ? l->world->dimension : l->dimension;
    if (mod_music(dim)) return MUSIC_MOD;
    if (dim == -1) return MUSIC_NETHER;
    if (dim == 1) return S.end_boss ? MUSIC_END_BOSS : MUSIC_END;
    if (l->player && l->player->is_creative && l->player->allow_flying) return MUSIC_CREATIVE;
    return MUSIC_GAME;
}

static void music_tick(int type) {
    const int mn = MUSIC_TYPES[type].min_delay, mx = MUSIC_TYPES[type].max_delay;
    if (S.music_has_current) {
        if (S.music_type != type) {
            sound_stop_handle(S.music_handle);
            S.time_until_next_music = rnd_range(0, mn / 2);
        }
        if (!sound_manager_is_playing(S.music_handle)) {
            S.music_has_current = 0;
            S.music_handle = 0;
            int d = rnd_range(mn, mx);
            if (d < S.time_until_next_music) S.time_until_next_music = d;
        }
    }
    if (S.time_until_next_music > mx) S.time_until_next_music = mx;
    if (!S.music_has_current && S.time_until_next_music-- <= 0) {
        /* PositionedSoundRecord.getMusicRecord: MUSIC category, volume 1, pitch 1, no attenuation */
        S.music_has_current = 1;
        S.music_type = type;
        S.music_handle = sound_play_ex(MUSIC_TYPES[type].event, SC_MUSIC, 0, 0, 0, 1.0f, 1.0f, 0);
        S.time_until_next_music = INT_MAX;
    }
}

void sound_update(struct Entity *listener, float partial) {
    if (!S.inited || !S.device) return;
    audio_mutex_lock(S.lock);
    if (listener) {
        /* SoundManager.setListener: the eye position, and AT / UP from the interpolated yaw and pitch through
         * MathHelper's sine table, as paulscode's setListenerPosition / setListenerOrientation take them */
        float pitch = listener->prevRotationPitch + (listener->rotationPitch - listener->prevRotationPitch) * partial;
        float yaw = listener->prevRotationYaw + (listener->rotationYaw - listener->prevRotationYaw) * partial;
        double d = listener->prevPosX + (listener->posX - listener->prevPosX) * (double)partial;
        double d2 = listener->prevPosY + (listener->posY - listener->prevPosY) * (double)partial + (double)listener->eyeHeight;
        double d3 = listener->prevPosZ + (listener->posZ - listener->prevPosZ) * (double)partial;
        const float rad = (float)M_PI / 180;
        float f4 = mh_cos((yaw + 90.0f) * rad), f5 = mh_sin((yaw + 90.0f) * rad);
        float f6 = mh_cos(-pitch * rad), f7 = mh_sin(-pitch * rad);
        float f8 = mh_cos((-pitch + 90.0f) * rad), f9 = mh_sin((-pitch + 90.0f) * rad);
        S.lx = (float)d; S.ly = (float)d2; S.lz = (float)d3;
        S.lat[0] = f4 * f6; S.lat[1] = f7; S.lat[2] = f5 * f6;
        S.lup[0] = f4 * f8; S.lup[1] = f9; S.lup[2] = f5 * f8;
    }
    /* SoundHandler.setSoundLevel (GameSettings.setSoundLevel, the sound options' sliders): a master level of 0 is
     * stopSounds; for any other category SoundManager.setVolume stops each of its sounds whose clamped volume is now
     * 0 and gives the rest the new volume - a silent moving sound is stopped by any move of its slider */
    for (int cat = 0; cat < SC_COUNT; cat++) {
        float lvl = category_level(cat);
        if (lvl == S.last_level[cat]) continue;
        S.last_level[cat] = lvl;
        if (cat == SC_MASTER) {
            if (lvl <= 0.0f) stop_all_locked();
            continue;
        }
        for (int i = 0; i < S.n_entries; i++) {
            Entry *e = &S.entries[i];
            if (e->src.category != cat || snd_clampf(e->src.volume * lvl, 0.0f, 1.0f) > 0.0f) continue;
            Channel *c = find_handle(e->id);
            if (c) channel_release(c);
        }
    }
    for (int i = 0; i < MAX_CHANNELS; i++) {
        Channel *c = &S.ch[i];
        if (c->active) compute_gains(c);
    }
    audio_mutex_unlock(S.lock);
}

/* Minecraft.runTick (skipped while the game is paused), after World.updateEntities: MusicTicker.update, then
 * SoundHandler.update -> SoundManager.updateAllSounds */
void sound_tick(struct Entity *listener) {
    thread_guard_client_only("sound_tick");
    if (!S.inited || !S.device) return;
    music_tick(ambient_music_type(listener));
    audio_mutex_lock(S.lock);
    S.play_ticks++;
    if (g_ultrafps || memp_sound_cache_bytes() > 0) pcm_trim();
    pcm_ahead();   /* the high memory profile */
    /* tickableSounds, in the order they started: update(), then a done one is stopped (it stays in the list until it
     * is removed below, and keeps being updated until then) and the others are moved. The update functions only
     * read the game's state; they never call back into the sound engine. */
    for (int i = 0; i < S.n_entries; i++) {
        Entry *e = &S.entries[i];
        if (!e->tick) continue;
        if (e->tick(e->ctx, &e->st)) {
            Channel *c = find_handle(e->id);
            if (c) channel_release(c);
            continue;
        }
        source_update_locked(e->id, e->st.x, e->st.y, e->st.z, e->st.volume, e->st.pitch);
    }
    /* playingSounds: a source that is not playing and is at least 20 ticks old is removed (removeSource) */
    int n = 0;
    for (int i = 0; i < S.n_entries; i++) {
        Entry *e = &S.entries[i];
        if (!source_playing(e->id) && e->stop_time <= S.play_ticks) {
            Channel *c = find_handle(e->id);
            if (c) channel_release(c);
            continue;
        }
        if (n != i) S.entries[n] = *e;
        n++;
    }
    S.n_entries = n;
    audio_mutex_unlock(S.lock);
    for (int i = 0; i < 64; i++) {               /* delayedSounds that are due */
        Delayed *d = &S.delayed[i];
        if (!d->used || d->due > S.play_ticks) continue;
        d->used = 0;
        sound_play_at(d->event, d->category, d->x, d->y, d->z, d->volume, d->pitch);
    }
}

/* SoundManager.pauseAllSounds (the pause menu in single player): every source in playingSounds is paused and holds
 * its place */
void sound_pause_all(void) {
    if (!S.inited || !S.lock) return;
    audio_mutex_lock(S.lock);
    for (int i = 0; i < MAX_CHANNELS; i++) if (S.ch[i].active) S.ch[i].paused = 1;
    audio_mutex_unlock(S.lock);
}

/* SoundManager.resumeAllSounds: sndSystem.play on every source in playingSounds. A paused one continues; one that
 * has already finished (or was stopped) but is not yet removed - it ended within its first 20 ticks, or since the
 * last tick - is played again from the start, as paulscode's play() does for a stopped source. */
void sound_resume_all(void) {
    if (!S.inited || !S.lock) return;
    audio_mutex_lock(S.lock);
    for (int i = 0; i < MAX_CHANNELS; i++) S.ch[i].paused = 0;
    for (int i = 0; i < S.n_entries; i++) {
        Entry *e = &S.entries[i];
        if (find_handle(e->id)) continue;
        if (e->src.pcm && e->src.pcm->state == PCM_FAILED) continue;
        Channel *c = channel_alloc(e->src.stream);
        *c = e->src;
        c->active = 1;
        c->paused = 0;
        c->pos = 0.0;
        c->gains_started = 0;
        c->filling = 0;
        c->stream_state = STREAM_NEED_OPEN;
        compute_gains(c);
    }
    audio_mutex_unlock(S.lock);
}

/* SoundManager.playDelayedSound(sound, ticks); also what WorldClient.playSound(..., distanceDelay=true) does for
 * sounds more than 10 blocks away: delay = sqrt(distance^2) / 40 * 20 ticks (thunder, far firework blasts) */
void sound_play_delayed(const char *event, int category, float x, float y, float z, float volume, float pitch, int ticks) {
    if (!S.inited || !event) return;
    if (ticks <= 0) { sound_play_at(event, category, x, y, z, volume, pitch); return; }
    for (int i = 0; i < 64; i++) {
        Delayed *d = &S.delayed[i];
        if (d->used) continue;
        d->used = 1;
        d->due = S.play_ticks + ticks;
        snprintf(d->event, sizeof d->event, "%s", event);
        d->category = category;
        d->x = x; d->y = y; d->z = z; d->volume = volume; d->pitch = pitch;
        return;
    }
}
