/* sound.c - port of SoundHandler / SoundManager / SoundEventAccessor / MusicTicker (1.12.2) on top of our own
 * Vorbis decoder and a software mixer.
 *
 * Threads:
 *   game thread   - sound_* API: event lookup, variant selection, channel allocation, gains from listener.
 *   loader thread - reads .ogg assets; fully decodes non-streaming sounds into a PCM cache, opens streaming
 *                   decoders for "stream": true sounds (music, records) so the game never hitches.
 *   audio thread  - backend output thread calling mix(): resamples (pitch) + pans every channel, decoding
 *                   streams incrementally into per-channel buffers.
 * Everything shared (channels, cache entry state, load queue) is guarded by one mutex. */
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
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* paulscode SoundSystemConfig defaults (Minecraft sets no others): 28 normal and 4 streaming sources */
#define MAX_NORMAL 28
#define MAX_STREAM 4
#define MAX_CHANNELS (MAX_NORMAL + MAX_STREAM)
#define LOAD_QUEUE 512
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

typedef struct {
    char ns[32];
    char path[160];    /* "sounds/dig/stone1.ogg" */
    int state;
    int16_t *data;
    int channels, rate;
    int64_t frames;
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
} Channel;

/* SoundManager.playDelayedSound / delayedSounds: started when the tick counter reaches `due` */
typedef struct { int used; int64_t due; char event[96]; int category; float x, y, z, volume, pitch; } Delayed;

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
    Pcm *queue[LOAD_QUEUE];
    int q_head, q_tail;

    float *mixbuf;

    /* listener */
    int has_listener;
    double lx, ly, lz;
    float lyaw;

    /* MusicTicker */
    int music_has_current;
    uint32_t music_handle;
    int music_type;
    int time_until_next_music;
    int credits_screen, end_boss;

    uint32_t rng;
    Delayed delayed[64];
    int64_t play_ticks;   /* SoundManager.playTime */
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

static void compute_gains(Channel *c) {
    float cat = c->category == SC_MASTER ? 1.0f : category_level(c->category);
    float g = snd_clampf(c->volume * cat, 0.0f, 1.0f) * category_level(SC_MASTER);
    float gl = g, gr = g;
    if (c->positional && S.has_listener) {
        double dx = c->x - S.lx, dy = c->y - S.ly, dz = c->z - S.lz;
        double dist = sqrt(dx * dx + dy * dy + dz * dz);
        /* paulscode LINEAR model: gain = 1 - distance / distOrRoll, clamped */
        float att = dist <= 0 ? 1.0f : dist >= c->att_dist ? 0.0f : (float)(1.0 - dist / c->att_dist);
        g *= snd_clampf(att, 0.0f, 1.0f);
        gl = gr = g;
        if (c->src_channels != 2 && dist > 1e-3) {
            /* listener right vector for Minecraft yaw (yaw 0 faces +Z, right hand points to -X) */
            double yaw = S.lyaw * M_PI / 180.0;
            double rx = -cos(yaw), rz = -sin(yaw);
            double pan = (dx * rx + dz * rz) / dist;          /* -1 left .. 1 right */
            if (pan < -1) pan = -1;
            if (pan > 1) pan = 1;
            double a = (pan + 1.0) * M_PI / 4.0;              /* constant power, unity at centre */
            gl = g * (float)fmin(1.0, M_SQRT2 * cos(a));
            gr = g * (float)fmin(1.0, M_SQRT2 * sin(a));
        }
    }
    c->gl = gl;
    c->gr = gr;
    if (!c->gains_started) { c->cur_gl = gl; c->cur_gr = gr; }
}

/* paulscode Library.getNextChannel: from the round-robin position, the first channel whose source is not playing (a
 * finished or a paused one); when all are playing, the channel at the position is taken over (no Minecraft sound has
 * priority). The position moves past the channel handed out. */
static int next_channel[2];

static Channel *channel_alloc(int stream) {
    int lo = stream ? MAX_NORMAL : 0, n = stream ? MAX_STREAM : MAX_NORMAL;
    int *next = &next_channel[stream ? 1 : 0];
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

static Pcm *pcm_get(const char *ns, const char *path) {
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

/* ------------------------------------------------------------------------------------------------ */
/* loader thread                                                                                    */

static void loader_main(void *arg) {
    (void)arg;
    while (!S.quit) {
        int did = 0;
        Pcm *p = NULL;
        audio_mutex_lock(S.lock);
        if (S.q_head != S.q_tail) { p = S.queue[S.q_head]; S.q_head = (S.q_head + 1) % LOAD_QUEUE; }
        audio_mutex_unlock(S.lock);
        if (p) {
            size_t len;
            uint8_t *data = assets_load(p->ns, p->path, &len);
            int ch = 0, rate = 0;
            int64_t frames = 0;
            int16_t *pcm = data ? vorbis_decode_s16(data, len, &ch, &rate, &frames) : NULL;
            free(data);
            if (!pcm) log_warn("sound: unable to decode %s:%s", p->ns, p->path);
            audio_mutex_lock(S.lock);
            p->data = pcm;
            p->channels = ch;
            p->rate = rate;
            p->frames = frames;
            p->state = pcm && frames > 0 && rate > 0 && ch > 0 ? PCM_READY : PCM_FAILED;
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

static void mix_callback(void *user, int16_t *out, int frames) {
    (void)user;
    while (frames > 0) {
        int n = frames > MIX_CHUNK ? MIX_CHUNK : frames;
        float *acc = S.mixbuf;
        memset(acc, 0, (size_t)n * 2 * sizeof(float));
        audio_mutex_lock(S.lock);
        for (int i = 0; i < MAX_CHANNELS; i++) {
            Channel *c = &S.ch[i];
            if (!c->active || c->paused) continue;
            if (!mix_channel(c, acc, n)) channel_release(c);
        }
        audio_mutex_unlock(S.lock);
        for (int i = 0; i < n * 2; i++) {
            float s = acc[i] * 32767.0f;
            if (!(s == s)) s = 0;
            out[i] = (int16_t)(s > 32767.0f ? 32767 : s < -32768.0f ? -32768 : (int)lrintf(s));
        }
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
    __atomic_store_n(&S.device, 1, __ATOMIC_SEQ_CST);
    log_info("sound: engine started (%d Hz stereo)", AUDIO_RATE);
}

static int sound_init_common(int offline) {
    if (S.inited) return S.device != 0;
    memset(&S, 0, sizeof S);
    next_channel[0] = next_channel[1] = 0;
    S.rng = (uint32_t)(audio_time_seconds() * 1000003.0) | 1u;
    S.next_id = 1;
    S.time_until_next_music = 100;
    S.music_type = -1;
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
    for (int i = 0; i < MAX_CHANNELS; i++) channel_release(&S.ch[i]);
    S.q_head = S.q_tail = 0;
    free_registry();   /* MusicTicker notices on its next update that the current music stopped */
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

static uint32_t play_sound(const char *event, int category, float x, float y, float z, float volume, float pitch, int attenuate, int loop) {
    if (!S.inited || !event) return 0;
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
        if (pcm->state == PCM_NEW) {
            int nt = (S.q_tail + 1) % LOAD_QUEUE;
            if (nt != S.q_head) { S.queue[S.q_tail] = pcm; S.q_tail = nt; pcm->state = PCM_QUEUED; }
        }
        if (pcm->state == PCM_FAILED || pcm->state == PCM_NEW) { audio_mutex_unlock(S.lock); return 0; }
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
    audio_mutex_unlock(S.lock);
    return id;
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
    if (pcm->state == PCM_NEW) {
        int nt = (S.q_tail + 1) % LOAD_QUEUE;
        if (nt != S.q_head) { S.queue[S.q_tail] = pcm; S.q_tail = nt; pcm->state = PCM_QUEUED; }
    }
    if (pcm->state == PCM_FAILED || pcm->state == PCM_NEW) { audio_mutex_unlock(S.lock); return 0; }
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

static Channel *find_handle(uint32_t id) {
    if (!id) return NULL;
    for (int i = 0; i < MAX_CHANNELS; i++) if (S.ch[i].active && S.ch[i].id == id) return &S.ch[i];
    return NULL;
}

void sound_stop_handle(uint32_t handle) {
    if (!S.inited || !S.lock) return;
    audio_mutex_lock(S.lock);
    Channel *c = find_handle(handle);
    if (c) channel_release(c);
    audio_mutex_unlock(S.lock);
}

/* ITickableSound support (MovingSound: ElytraSound, GuardianSound, MovingSoundMinecart[Riding]): SoundManager.updateAllSounds
 * re-reads position, volume and pitch of a tickable sound every tick. Volume/pitch are the sound's own values; the
 * variant's sounds.json volume/pitch factors picked at start are kept. */
void sound_update_handle(uint32_t handle, float x, float y, float z, float volume, float pitch) {
    if (!S.inited || !S.lock) return;
    audio_mutex_lock(S.lock);
    Channel *c = find_handle(handle);
    if (c) {
        c->x = x; c->y = y; c->z = z;
        c->volume = volume * c->vol_factor;
        c->pitch = snd_clampf(pitch * c->pitch_factor, 0.5f, 2.0f);
        compute_gains(c);
    }
    audio_mutex_unlock(S.lock);
}

int sound_is_playing(uint32_t handle) {
    if (!S.inited || !S.lock) return 0;
    audio_mutex_lock(S.lock);
    int r = find_handle(handle) != NULL;
    audio_mutex_unlock(S.lock);
    return r;
}

void sound_stop(const char *event, int category) {
    if (!S.inited || !S.lock) return;
    const char *name = event ? strip_ns(event) : "";
    audio_mutex_lock(S.lock);
    for (int i = 0; i < MAX_CHANNELS; i++) {
        Channel *c = &S.ch[i];
        if (!c->active) continue;
        if (category >= 0 && c->category != category) continue;
        if (*name && strcmp(c->event, name) != 0) continue;
        channel_release(c);
    }
    audio_mutex_unlock(S.lock);
}

void sound_stop_all(void) { sound_stop("", -1); }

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
        if (!sound_is_playing(S.music_handle)) {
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
        /* SoundManager.setListener */
        S.lx = listener->prevPosX + (listener->posX - listener->prevPosX) * partial;
        S.ly = listener->prevPosY + (listener->posY - listener->prevPosY) * partial + listener->eyeHeight;
        S.lz = listener->prevPosZ + (listener->posZ - listener->prevPosZ) * partial;
        S.lyaw = listener->prevRotationYaw + (listener->rotationYaw - listener->prevRotationYaw) * partial;
        S.has_listener = 1;
    } else S.has_listener = 0;
    int master_off = category_level(SC_MASTER) <= 0.0f;
    for (int i = 0; i < MAX_CHANNELS; i++) {
        Channel *c = &S.ch[i];
        if (!c->active) continue;
        if (master_off) channel_release(c);                /* SoundHandler.setSoundLevel(MASTER, 0) stops all */
        else compute_gains(c);
    }
    audio_mutex_unlock(S.lock);
}

/* Minecraft.runTick (skipped while the game is paused): MusicTicker.update, then SoundHandler.update */
void sound_tick(struct Entity *listener) {
    thread_guard_client_only("sound_tick");
    if (!S.inited || !S.device) return;
    music_tick(ambient_music_type(listener));
    S.play_ticks++;                              /* SoundManager.updateAllSounds */
    for (int i = 0; i < 64; i++) {               /* due delayed sounds */
        Delayed *d = &S.delayed[i];
        if (!d->used || d->due > S.play_ticks) continue;
        d->used = 0;
        sound_play_at(d->event, d->category, d->x, d->y, d->z, d->volume, d->pitch);
    }
}

/* SoundManager.pauseAllSounds / resumeAllSounds (the pause menu in singleplayer): playing channels hold their place */
void sound_pause_all(void) {
    if (!S.inited || !S.lock) return;
    audio_mutex_lock(S.lock);
    for (int i = 0; i < MAX_CHANNELS; i++) if (S.ch[i].active) S.ch[i].paused = 1;
    audio_mutex_unlock(S.lock);
}

void sound_resume_all(void) {
    if (!S.inited || !S.lock) return;
    audio_mutex_lock(S.lock);
    for (int i = 0; i < MAX_CHANNELS; i++) S.ch[i].paused = 0;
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
