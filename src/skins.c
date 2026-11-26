/* skins.c - player skins and capes (net.minecraft.client.resources.DefaultPlayerSkin, SkinManager,
 * net.minecraft.client.network.NetworkPlayerInfo's textures, renderer.ImageBufferDownload and
 * renderer.ThreadDownloadImageData).
 *
 * A server hands each player's GameProfile to the client with its "textures" property: base64 JSON naming the skin,
 * cape and elytra URLs on textures.minecraft.net, signed by Mojang (an offline-mode server behind a proxy passes the
 * proxy's on; a LAN host sends its own session's). Vanilla checks the signature, then ThreadDownloadImageData takes
 * the image from the skin cache (<assets>/skins/<hash[0..2]>/<hash>) when it is there and otherwise downloads it
 * from its URL on a "Texture Downloader" thread into that cache file - only ever a URL such a property named (on
 * .minecraft.net or .mojang.com: isWhitelistedDomain), never one of the client's own making. Until the download is
 * in, the player keeps the default skin of its UUID; a reply that is not 2xx, or a failed connection, leaves it there
 * for the session (a failure other than the status is logged, as "Couldn't download http texture"). A skull shows the
 * legacy Steve placeholder while its owner's skin downloads, as SkinManager.loadSkin's texture object does. */
#include "skins.h"
#include "net.h"
#include "assets.h"
#include "textures.h"
#include "util.h"
#include "options.h"
#include "server.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void remember_url(const char *url);   /* the skin cache, below */

/* ------------------------------------------------------------------ DefaultPlayerSkin */
static int32_t uuid_hash(int64_t most, int64_t least) {   /* java.util.UUID.hashCode */
    uint64_t hilo = (uint64_t)most ^ (uint64_t)least;
    return (int32_t)(uint32_t)(hilo >> 32) ^ (int32_t)(uint32_t)hilo;
}

int skins_default_slim(int64_t most, int64_t least) { return (uuid_hash(most, least) & 1) == 1; }

const char *skins_default(int64_t most, int64_t least) {
    return skins_default_slim(most, least) ? "textures/entity/alex.png" : "textures/entity/steve.png";
}

/* ------------------------------------------------------------------ the textures property */
static RsaKey g_pubkey;
static int g_pubkey_state;   /* 0 not tried, 1 loaded, -1 unavailable */

/* YggdrasilMinecraftSessionService's publicKey: yggdrasil_session_pubkey.der inside authlib, read from the
 * launcher's libraries next to the assets */
static const RsaKey *session_pubkey(void) {
    if (g_pubkey_state) return g_pubkey_state > 0 ? &g_pubkey : NULL;
    if (!assets_root()) return NULL;
    g_pubkey_state = -1;
    static const char *const VERSIONS[] = {"1.5.25", "1.5.24", "1.5.22", "1.5.21"};
    for (size_t i = 0; i < sizeof VERSIONS / sizeof VERSIONS[0]; i++) {
        char path[1200];
        snprintf(path, sizeof path, "%s/libraries/com/mojang/authlib/%s/authlib-%s.jar", assets_root(), VERSIONS[i], VERSIONS[i]);
        Zip *z = zip_open(path);
        if (!z) continue;
        size_t len = 0;
        uint8_t *der = zip_read(z, "yggdrasil_session_pubkey.der", &len);
        zip_close(z);
        if (der && rsa_key_from_der(&g_pubkey, der, len) == 0) g_pubkey_state = 1;
        free(der);
        if (g_pubkey_state > 0) break;
    }
    if (g_pubkey_state < 0) log_warn("skins: no yggdrasil_session_pubkey.der in the authlib library; signed textures are refused");
    return g_pubkey_state > 0 ? &g_pubkey : NULL;
}

/* Property.isSignatureValid: SHA1withRSA over the value's bytes */
int skins_signature_valid(const RsaKey *k, const char *value, const char *signature) {
    if (!k || !signature || !*signature) return 0;
    size_t slen = 0;
    uint8_t *sig = net_base64_decode(signature, &slen);
    if (!sig) return 0;
    int ok = 0;
    uint8_t em[RSA_MAX_LIMBS * 4];
    if (slen == k->n_bytes && slen <= sizeof em && rsa_modexp(k, sig, slen, k->e, k->e_len, em) == 0) {
        /* EMSA-PKCS1-v1_5: 00 01 FF..FF 00 DigestInfo(SHA-1) hash */
        static const uint8_t DI[15] = {0x30, 0x21, 0x30, 0x09, 0x06, 0x05, 0x2b, 0x0e, 0x03, 0x02, 0x1a, 0x05, 0x00, 0x04, 0x14};
        uint8_t h[20];
        Sha1 s;
        sha1_init(&s);
        sha1_update(&s, (const uint8_t *)value, strlen(value));
        sha1_final(&s, h);
        size_t n = k->n_bytes, ps = n - 3 - sizeof DI - sizeof h;
        if (n >= 3 + sizeof DI + sizeof h + 8 && em[0] == 0 && em[1] == 1 && em[2 + ps] == 0 &&
            !memcmp(em + 3 + ps, DI, sizeof DI) && !memcmp(em + 3 + ps + sizeof DI, h, sizeof h)) {
            ok = 1;
            for (size_t i = 0; i < ps; i++) if (em[2 + i] != 0xFF) { ok = 0; break; }
        }
    }
    free(sig);
    return ok;
}

/* YggdrasilMinecraftSessionService.isWhitelistedDomain: the URL's host ends in .minecraft.net or .mojang.com */
int skins_url_whitelisted(const char *url) {
    const char *p = strstr(url, "://");
    if (!p) return 0;
    p += 3;
    const char *end = p;
    while (*end && *end != '/' && *end != ':' && *end != '?' && *end != '#') end++;
    size_t n = (size_t)(end - p);
    static const char *const DOMAINS[2] = {".minecraft.net", ".mojang.com"};
    for (int i = 0; i < 2; i++) {
        size_t l = strlen(DOMAINS[i]);
        if (n >= l && !strncmp(end - l, DOMAINS[i], l)) return 1;
    }
    return 0;
}

/* MinecraftProfileTexture.getHash: FilenameUtils.getBaseName(url) */
void skins_texture_hash(const char *url, char out[72]) {
    const char *b = url;
    for (const char *p = url; *p; p++) if (*p == '/' || *p == '\\') b = p + 1;
    size_t n = strlen(b);
    const char *dot = strrchr(b, '.');
    if (dot) n = (size_t)(dot - b);
    if (n > 71) n = 71;
    memcpy(out, b, n);
    out[n] = 0;
}

int skins_parse_property(const char *value, const char *signature, const uint8_t profile_uuid[16],
                         char hashes[3][72], uint8_t *slim) {
    for (int i = 0; i < 3; i++) hashes[i][0] = 0;
    *slim = 0;
    if (!value) return 0;
    /* getTextures(profile, requireSecure = true) */
    if (!skins_signature_valid(session_pubkey(), value, signature)) return 0;
    size_t len = 0;
    uint8_t *json = net_base64_decode(value, &len);
    if (!json) return 0;
    char *text = xmalloc(len + 1);
    memcpy(text, json, len);
    text[len] = 0;
    free(json);
    JVal *j = json_parse(text);
    free(text);
    if (!j || j->type != J_OBJ) { json_free(j); return 0; }
    uint8_t pid[16];
    int ok = uuid_parse_hex(json_str(j, "profileId", ""), pid) && !memcmp(pid, profile_uuid, 16);
    const JVal *t = json_get(j, "textures");
    static const char *const TYPES[3] = {"SKIN", "CAPE", "ELYTRA"};
    for (int i = 0; ok && t && t->type == J_OBJ && i < t->count; i++)
        if (!skins_url_whitelisted(json_str(t->items[i], "url", ""))) ok = 0;   /* one foreign URL voids the whole map */
    for (int i = 0; ok && t && t->type == J_OBJ && i < 3; i++) {
        const JVal *tex = json_get(t, TYPES[i]);
        if (!tex || tex->type != J_OBJ) continue;
        skins_texture_hash(json_str(tex, "url", ""), hashes[i]);
        remember_url(json_str(tex, "url", ""));
        if (i == 0) {
            const JVal *meta = json_get(tex, "metadata");
            *slim = meta && !strcmp(json_str(meta, "model", ""), "slim");
        }
    }
    json_free(j);
    if (!ok) for (int i = 0; i < 3; i++) hashes[i][0] = 0;
    return ok;
}

/* ------------------------------------------------------------------ the skin cache */
/* SkinManager's texture objects, "skins/<hash>": a ThreadDownloadImageData each. The URL of each hash a textures
 * property named (MinecraftProfileTexture.getUrl) is remembered as the property is read, for the download. */
enum { SK_NONE, SK_LOADED, SK_DOWNLOADING, SK_FAILED };
typedef struct SkinJob SkinJob;
typedef struct {
    char hash[72], path[80];
    int state;            /* SK_*: SK_NONE no cache file and no URL; SK_FAILED the download did not deliver */
    int is_skin;
    SkinJob *job;         /* SK_DOWNLOADING: the "Texture Downloader #n" thread's work */
} Cached;
static Cached **g_cache;
static int g_cache_n, g_cache_cap, g_cache_gen = -1;
typedef struct { char hash[72], url[256]; } KnownUrl;
static KnownUrl *g_urls;
static int g_url_n, g_url_cap;
int g_skins_download = 1;   /* skins.h: 0 keeps every texture to the cache */

/* MinecraftProfileTexture: the hash and the URL it came from */
static void remember_url(const char *url) {
    if (!url || !*url || strlen(url) >= sizeof g_urls[0].url) return;
    char hash[72];
    skins_texture_hash(url, hash);
    if (!hash[0]) return;
    for (int i = 0; i < g_url_n; i++)
        if (!strcmp(g_urls[i].hash, hash)) { snprintf(g_urls[i].url, sizeof g_urls[i].url, "%s", url); return; }
    if (g_url_n == g_url_cap) {
        g_url_cap = g_url_cap ? g_url_cap * 2 : 16;
        g_urls = xrealloc(g_urls, sizeof *g_urls * (size_t)g_url_cap);
    }
    snprintf(g_urls[g_url_n].hash, sizeof g_urls[0].hash, "%s", hash);
    snprintf(g_urls[g_url_n].url, sizeof g_urls[0].url, "%s", url);
    g_url_n++;
}

static const char *known_url(const char *hash) {
    for (int i = 0; i < g_url_n; i++) if (!strcmp(g_urls[i].hash, hash)) return g_urls[i].url;
    return NULL;
}

/* ImageBufferDownload.setAreaOpaque / setAreaTransparent on a 64x64 RGBA image */
static void area_opaque(uint8_t *px, int x0, int y0, int x1, int y1) {
    for (int x = x0; x < x1; x++)
        for (int y = y0; y < y1; y++) px[(y * 64 + x) * 4 + 3] = 255;
}

static void area_transparent(uint8_t *px, int x0, int y0, int x1, int y1) {
    for (int x = x0; x < x1; x++)
        for (int y = y0; y < y1; y++) if (px[(y * 64 + x) * 4 + 3] < 128) return;   /* already has transparency */
    for (int x = x0; x < x1; x++)
        for (int y = y0; y < y1; y++) px[(y * 64 + x) * 4 + 3] = 0;
}

/* Graphics.drawImage(img, dx1, dy1, dx2, dy2, sx1, sy1, sx2, sy2): the source rectangle copied into the destination
 * one, mirrored where the destination runs backwards (all the legacy-skin copies are 1:1 and mirror in x only) */
static void copy_rect(uint8_t *px, int dx1, int dy1, int dx2, int dy2, int sx1, int sy1, int sx2, int sy2) {
    (void)sx2; (void)sy2;
    int w = dx1 < dx2 ? dx2 - dx1 : dx1 - dx2, h = dy2 - dy1;
    for (int y = 0; y < h; y++)
        for (int i = 0; i < w; i++) {
            int dx = dx1 < dx2 ? dx1 + i : dx1 - 1 - i;
            memcpy(&px[((dy1 + y) * 64 + dx) * 4], &px[((sy1 + y) * 64 + sx1 + i) * 4], 4);
        }
}

/* ImageBufferDownload.parseUserSkin: a 64x32 legacy skin gets the 1.8 lower half (the leg and arm copies), then the
 * base layer is made opaque and an all-opaque legacy hat cleared */
uint8_t *skins_parse_user_skin(const uint8_t *src, int w, int h) {
    uint8_t *px = xcalloc(64 * 64, 4);
    for (int y = 0; y < h && y < 64; y++)
        for (int x = 0; x < w && x < 64; x++) memcpy(&px[(y * 64 + x) * 4], &src[(y * w + x) * 4], 4);
    int legacy = h == 32;
    if (legacy) {
        copy_rect(px, 24, 48, 20, 52, 4, 16, 8, 20);
        copy_rect(px, 28, 48, 24, 52, 8, 16, 12, 20);
        copy_rect(px, 20, 52, 16, 64, 8, 20, 12, 32);
        copy_rect(px, 24, 52, 20, 64, 4, 20, 8, 32);
        copy_rect(px, 28, 52, 24, 64, 0, 20, 4, 32);
        copy_rect(px, 32, 52, 28, 64, 12, 20, 16, 32);
        copy_rect(px, 40, 48, 36, 52, 44, 16, 48, 20);
        copy_rect(px, 44, 48, 40, 52, 48, 16, 52, 20);
        copy_rect(px, 36, 52, 32, 64, 48, 20, 52, 32);
        copy_rect(px, 40, 52, 36, 64, 44, 20, 48, 32);
        copy_rect(px, 44, 52, 40, 64, 40, 20, 44, 32);
        copy_rect(px, 48, 52, 44, 64, 52, 20, 56, 32);
    }
    area_opaque(px, 0, 0, 32, 16);
    if (legacy) area_transparent(px, 32, 0, 64, 32);
    area_opaque(px, 0, 16, 64, 32);
    area_opaque(px, 16, 48, 48, 64);
    return px;
}

/* ThreadDownloadImageData.loadTextureFromServer's work, off the game's thread: GET the URL into the cache file
 * (FileUtils.copyInputStreamToFile), read it back (ImageIO.read) and, for a skin, ImageBufferDownload.parseUserSkin.
 * Returns 1 with the image in *px (NULL when the file is not an image: ImageIO.read's null, which vanilla still
 * reports as available), 0 when nothing came: a reply that is not 2xx returns at once, unlogged; an exception is
 * logged as vanilla logs it. */
int skins_download(const char *url, const char *file, int is_skin, uint8_t **px, int *w, int *h) {
    *px = NULL;
    *w = *h = 0;
    char dir[1300], err[600] = "";
    snprintf(dir, sizeof dir, "%s", file);
    char *slash = strrchr(dir, '/');
    if (slash) { *slash = 0; dir_create_all(dir); }   /* copyInputStreamToFile: openOutputStream makes the parents */
    if (!net_http_download(url, NULL, 0, file, 0, NULL, NULL, NULL, err, sizeof err)) {
        remove(file);   /* what a broken copy leaves is no cached image */
        /* getResponseCode() / 100 != 2: returns without a word; anything else is "Couldn't download http texture" */
        if (!strstr(err, "Server returned HTTP response code")) log_warn("Couldn't download http texture: %s", err);
        return 0;
    }
    size_t len = 0;
    uint8_t *data = file_read(file, &len);
    uint8_t *img = data ? png_decode(data, len, w, h) : NULL;
    free(data);
    if (img && is_skin) {
        uint8_t *p2 = skins_parse_user_skin(img, *w, *h);
        free(img);
        img = p2;
        *w = *h = 64;
    }
    *px = img;
    return 1;
}

struct SkinJob {
    char url[256], file[1300];
    int is_skin;
    volatile int done;
    int ok, w, h;
    uint8_t *px;
    NetThread *thread;
};

static void skin_job_main(void *arg) {
    SkinJob *j = arg;
    j->ok = skins_download(j->url, j->file, j->is_skin, &j->px, &j->w, &j->h);
    j->done = 1;
}

/* the image a texture object ends up with: its pixels, or - for no image - the placeholder's
 * (SimpleTexture.loadTexture of DefaultPlayerSkin.getDefaultSkinLegacy) */
static void set_texture(Cached *c, const uint8_t *px, int w, int h) {
    if (px) { tex_set_pixels(c->path, px, w, h); return; }
    int sw = 0, sh = 0;
    uint8_t *steve = tex_pixels("textures/entity/steve.png", &sw, &sh);
    if (steve) tex_set_pixels(c->path, steve, sw, sh);
    free(steve);
}

/* SC_SKIN_DOWNLOAD=0: the skin cache only, for a player who wants no request made on a server's say-so */
static int skin_download_allowed(void) {
    static int allowed = -1;
    if (allowed < 0) {
        const char *e = getenv("SC_SKIN_DOWNLOAD");
        allowed = !(e && *e && atoi(e) == 0);
    }
    return allowed;
}

/* SkinManager.loadSkin: "skins/<hash>", from the cache file or downloaded into it. Returns the texture once it is
 * available (the callback's skinAvailable), NULL before; placeholder 1 (a skull's direct use of the location)
 * returns it as soon as the texture object exists, showing the legacy Steve until the image is in. */
static const char *cached_texture(const char *hash, int is_skin, int placeholder) {
    if (!hash || !*hash) return NULL;
    if (g_cache_gen != assets_generation()) {   /* a resource reload: the texture objects load again */
        int k = 0;
        for (int i = 0; i < g_cache_n; i++) {
            if (g_cache[i]->state == SK_DOWNLOADING) g_cache[k++] = g_cache[i];   /* its thread still writes into it */
            else free(g_cache[i]);
        }
        g_cache_n = k;
        g_cache_gen = assets_generation();
    }
    Cached *c = NULL;
    for (int i = 0; i < g_cache_n && !c; i++) if (!strcmp(g_cache[i]->hash, hash)) c = g_cache[i];
    if (!c) {
        if (g_cache_n == g_cache_cap) {
            g_cache_cap = g_cache_cap ? g_cache_cap * 2 : 16;
            g_cache = xrealloc(g_cache, sizeof *g_cache * (size_t)g_cache_cap);
        }
        c = g_cache[g_cache_n++] = xcalloc(1, sizeof *c);
        snprintf(c->hash, sizeof c->hash, "%s", hash);
        snprintf(c->path, sizeof c->path, "skins/%s", hash);
        c->is_skin = is_skin;
        c->state = SK_NONE;
        char file[1300];
        snprintf(file, sizeof file, "%s/assets/skins/%.2s/%s", assets_root(), strlen(hash) > 2 ? hash : "xx", hash);
        size_t len = 0;
        uint8_t *data = file_read(file, &len);
        if (data) {   /* loadTexture: the cache file (an unreadable image is still "available", the placeholder shown) */
            int w = 0, h = 0;
            uint8_t *px = png_decode(data, len, &w, &h);
            free(data);
            if (px && is_skin) {
                uint8_t *p2 = skins_parse_user_skin(px, w, h);
                free(px);
                px = p2;
                w = h = 64;
            }
            set_texture(c, px, w, h);
            free(px);
            c->state = SK_LOADED;
        } else if (known_url(hash) && g_skins_download && skin_download_allowed()) {
            SkinJob *j = xcalloc(1, sizeof *j);
            snprintf(j->url, sizeof j->url, "%s", known_url(hash));
            snprintf(j->file, sizeof j->file, "%s", file);
            j->is_skin = is_skin;
            set_texture(c, NULL, 0, 0);   /* the texture object: the placeholder until the image comes */
            c->job = j;
            c->state = SK_DOWNLOADING;
            j->thread = net_thread_start(skin_job_main, j);
        }
    }
    if (c->state == SK_DOWNLOADING && c->job->done) {   /* setBufferedImage, and the upload here on the game's thread */
        SkinJob *j = c->job;
        net_thread_join(j->thread);
        if (j->ok) set_texture(c, j->px, j->w, j->h);
        c->state = j->ok ? SK_LOADED : SK_FAILED;
        free(j->px);
        free(j);
        c->job = NULL;
    }
    if (c->state == SK_LOADED) return c->path;
    if (placeholder && (c->state == SK_DOWNLOADING || c->state == SK_FAILED)) return c->path;
    return NULL;
}

/* ------------------------------------------------------------------ AbstractClientPlayer */
static const NetPlayerInfo *player_info(const uint8_t uuid[16]) {
    for (int i = 0; i < g_net.player_count; i++) if (!memcmp(g_net.players[i].uuid, uuid, 16)) return &g_net.players[i];
    return NULL;
}

void skins_for_entity(const Entity *e, PlayerSkin *out) {
    memset(out, 0, sizeof *out);
    uint8_t u[16];
    uuid_to_bytes(e->uuid_most, e->uuid_least, u);
    const NetPlayerInfo *pi = player_info(u);
    out->skin = skins_default(e->uuid_most, e->uuid_least);
    out->slim = skins_default_slim(e->uuid_most, e->uuid_least);
    if (!pi) return;
    out->has_info = 1;
    /* NetworkPlayerInfo: the loaded textures, the default skin of the profile's UUID otherwise */
    int64_t most, least;
    uuid_from_bytes(pi->uuid, &most, &least);
    out->skin = skins_default(most, least);
    out->slim = skins_default_slim(most, least);
    const char *s = cached_texture(pi->tex_hash[0], 1, 0);
    if (s) {
        out->skin = s;
        out->slim = pi->skin_slim;   /* skinType from the texture's "model" metadata, "default" without it */
    }
    out->cape = cached_texture(pi->tex_hash[1], 0, 0);
    out->elytra = cached_texture(pi->tex_hash[2], 0, 0);
}

/* TileEntitySkullRenderer: SkinManager.loadSkinFromCache(profile) (the profile's own textures property, unsigned
 * allowed), else DefaultPlayerSkin.getDefaultSkin(EntityPlayer.getUUID(profile)) - the profile's Id, or the offline
 * UUID of its name */
const char *skins_for_owner(const Nbt *owner) {
    if (!owner) return "textures/entity/steve.png";
    const char *name = NULL, *id = NULL;
    if (owner->type == TAG_STRING) name = owner->str;
    else if (owner->type == TAG_COMPOUND) {
        name = nbt_string(owner, "Name", NULL);
        id = nbt_string(owner, "Id", NULL);
        const Nbt *props = nbt_get(owner, "Properties");
        const Nbt *list = props && props->type == TAG_COMPOUND ? nbt_get(props, "textures") : NULL;
        if (list && list->type == TAG_LIST && list->count > 0 && list->children[0]->type == TAG_COMPOUND) {
            const char *value = nbt_string(list->children[0], "Value", NULL);
            size_t len = 0;
            uint8_t *json = value ? net_base64_decode(value, &len) : NULL;
            if (json) {
                char *text = xmalloc(len + 1);
                memcpy(text, json, len);
                text[len] = 0;
                free(json);
                JVal *j = json_parse(text);
                free(text);
                const JVal *t = j ? json_get(j, "textures") : NULL;
                const JVal *skin = t ? json_get(t, "SKIN") : NULL;
                int ok = 1;
                for (int i = 0; t && t->type == J_OBJ && i < t->count; i++)
                    if (!skins_url_whitelisted(json_str(t->items[i], "url", ""))) ok = 0;
                char hash[72] = "";
                if (ok && skin && skin->type == J_OBJ) {
                    skins_texture_hash(json_str(skin, "url", ""), hash);
                    remember_url(json_str(skin, "url", ""));
                }
                json_free(j);
                const char *tex = cached_texture(hash, 1, 1);
                if (tex) return tex;
            }
        }
    }
    uint8_t u[16];
    if (id && uuid_parse_hex(id, u)) {
        int64_t most, least;
        uuid_from_bytes(u, &most, &least);
        return skins_default(most, least);
    }
    int blank = 1;   /* StringUtils.isBlank */
    for (const char *c = name; c && *c; c++) if (*c != ' ' && *c != '\t' && *c != '\n' && *c != '\r') blank = 0;
    if (blank) return "textures/entity/steve.png";
    sv_offline_uuid(name, u);
    int64_t most, least;
    uuid_from_bytes(u, &most, &least);
    return skins_default(most, least);
}

/* ------------------------------------------------------------------ helpers for the player list and the menus */
/* EntityPlayer.isWearing(EnumPlayerModelParts): the PLAYER_MODEL_FLAG byte (metadata 13). The local player's comes
 * back from the server as its own client settings; until it does, the options it sent are the answer. */
int skins_wearing(const Entity *e, int part) {
    int mask = 0;
    if (e->model_parts_set) mask = e->model_parts;
    else if (e->player) for (int i = 0; i < 7; i++) if (g_options.model_parts[i]) mask |= 1 << i;
    return (mask >> part & 1) != 0;
}

/* NetworkPlayerInfo.getLocationSkin for a player list entry */
const char *skins_for_uuid(const uint8_t uuid[16]) {
    const NetPlayerInfo *pi = player_info(uuid);
    int64_t most, least;
    uuid_from_bytes(uuid, &most, &least);
    const char *s = pi ? cached_texture(pi->tex_hash[0], 1, 0) : NULL;
    return s ? s : skins_default(most, least);
}

/* World.getPlayerEntityByUUID */
Entity *skins_player_by_uuid(World *w, const uint8_t uuid[16]) {
    if (!w) return NULL;
    int64_t most, least;
    uuid_from_bytes(uuid, &most, &least);
    for (int i = 0; i < world_player_count(w); i++) {
        Entity *e = world_player_at(w, i);
        if (e && e->uuid_most == most && e->uuid_least == least) return e;
    }
    return NULL;
}

/* AbstractClientPlayer.getDownloadImageSkin(getLocationSkin(name), name), as the spectator menu's player and team
 * entries use it: a skins.minecraft.net download by name (not made), whose texture until then - and so for good
 * here - is DefaultPlayerSkin.getDefaultSkin(getOfflineUUID(name)) */
const char *skins_legacy_for_name(const char *name) {
    uint8_t u[16];
    sv_offline_uuid(name ? name : "", u);
    int64_t most, least;
    uuid_from_bytes(u, &most, &least);
    return skins_default(most, least);
}

/* tests: whether yggdrasil_session_pubkey.der was found and parsed */
int skins_session_key_ok(void) { return session_pubkey() != NULL; }
