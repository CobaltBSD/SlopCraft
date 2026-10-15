/* skins.c - player skins and capes (net.minecraft.client.resources.DefaultPlayerSkin, SkinManager,
 * net.minecraft.client.network.NetworkPlayerInfo's textures, renderer.ImageBufferDownload, and the cache half of
 * renderer.ThreadDownloadImageData).
 *
 * A server hands each player's GameProfile to the client with its "textures" property: base64 JSON naming the skin,
 * cape and elytra URLs on textures.minecraft.net, signed by Mojang. Vanilla checks the signature, then
 * ThreadDownloadImageData takes the image from the launcher's skin cache (<assets>/skins/<hash[0..2]>/<hash>) when
 * it is there and downloads it from textures.minecraft.net when it is not. The download is a request to Microsoft's
 * servers, which SlopCraft does not make (DESIGN.md's first exception); everything else is here, so a skin or cape
 * the vanilla launcher has already cached is shown exactly as vanilla shows it, and one that is not cached leaves the
 * player on the default skin, which is also what vanilla shows until its download completes. */
#include "skins.h"
#include "net.h"
#include "assets.h"
#include "textures.h"
#include "util.h"
#include "options.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ DefaultPlayerSkin */
static int32_t uuid_hash(int64_t most, int64_t least) {   /* java.util.UUID.hashCode */
    uint64_t hilo = (uint64_t)most ^ (uint64_t)least;
    return (int32_t)(uint32_t)(hilo >> 32) ^ (int32_t)(uint32_t)hilo;
}

int skins_default_slim(int64_t most, int64_t least) { return (uuid_hash(most, least) & 1) == 1; }

const char *skins_default(int64_t most, int64_t least) {
    return skins_default_slim(most, least) ? "textures/entity/alex.png" : "textures/entity/steve.png";
}

static void uuid_split(const uint8_t u[16], int64_t *most, int64_t *least) {
    uint64_t m = 0, l = 0;
    for (int i = 0; i < 8; i++) { m = m << 8 | u[i]; l = l << 8 | u[8 + i]; }
    *most = (int64_t)m;
    *least = (int64_t)l;
}

/* UUID.fromString / UUIDTypeAdapter: 32 hex digits, dashes ignored; 0 when it is not a UUID */
static int uuid_parse(const char *s, uint8_t out[16]) {
    int n = 0;
    memset(out, 0, 16);
    for (; s && *s; s++) {
        int x;
        if (*s == '-') continue;
        if (*s >= '0' && *s <= '9') x = *s - '0';
        else if (*s >= 'a' && *s <= 'f') x = *s - 'a' + 10;
        else if (*s >= 'A' && *s <= 'F') x = *s - 'A' + 10;
        else return 0;
        if (n >= 32) return 0;
        out[n / 2] = (uint8_t)(out[n / 2] << 4 | x);
        n++;
    }
    return n == 32;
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
    int ok = uuid_parse(json_str(j, "profileId", ""), pid) && !memcmp(pid, profile_uuid, 16);
    const JVal *t = json_get(j, "textures");
    static const char *const TYPES[3] = {"SKIN", "CAPE", "ELYTRA"};
    for (int i = 0; ok && t && t->type == J_OBJ && i < t->count; i++)
        if (!skins_url_whitelisted(json_str(t->items[i], "url", ""))) ok = 0;   /* one foreign URL voids the whole map */
    for (int i = 0; ok && t && t->type == J_OBJ && i < 3; i++) {
        const JVal *tex = json_get(t, TYPES[i]);
        if (!tex || tex->type != J_OBJ) continue;
        skins_texture_hash(json_str(tex, "url", ""), hashes[i]);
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
typedef struct { char hash[72]; char path[80]; int state; } Cached;   /* state 1 loaded, -1 not in the cache */
static Cached *g_cache;
static int g_cache_n, g_cache_cap, g_cache_gen = -1;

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

/* SkinManager.loadSkin: "skins/<hash>", from the cache file; NULL when the image is not cached (it would be
 * downloaded, which is not done) */
static const char *cached_texture(const char *hash, int is_skin) {
    if (!hash || !*hash) return NULL;
    if (g_cache_gen != assets_generation()) { g_cache_n = 0; g_cache_gen = assets_generation(); }   /* reloaded */
    for (int i = 0; i < g_cache_n; i++)
        if (!strcmp(g_cache[i].hash, hash)) return g_cache[i].state > 0 ? g_cache[i].path : NULL;
    if (g_cache_n == g_cache_cap) {
        g_cache_cap = g_cache_cap ? g_cache_cap * 2 : 16;
        g_cache = xrealloc(g_cache, sizeof *g_cache * (size_t)g_cache_cap);
    }
    Cached *c = &g_cache[g_cache_n++];
    snprintf(c->hash, sizeof c->hash, "%s", hash);
    snprintf(c->path, sizeof c->path, "skins/%s", hash);
    c->state = -1;
    char file[1300];
    snprintf(file, sizeof file, "%s/assets/skins/%.2s/%s", assets_root(), strlen(hash) > 2 ? hash : "xx", hash);
    if (strlen(hash) <= 2) snprintf(file, sizeof file, "%s/assets/skins/xx/%s", assets_root(), hash);
    size_t len = 0;
    uint8_t *data = file_read(file, &len);
    if (!data) return NULL;
    int w = 0, h = 0;
    uint8_t *px = png_decode(data, len, &w, &h);
    free(data);
    if (!px) return NULL;
    if (is_skin) {
        uint8_t *p2 = skins_parse_user_skin(px, w, h);
        free(px);
        px = p2;
        w = h = 64;
    }
    tex_set_pixels(c->path, px, w, h);
    free(px);
    c->state = 1;
    return c->path;
}

/* ------------------------------------------------------------------ AbstractClientPlayer */
static const NetPlayerInfo *player_info(const uint8_t uuid[16]) {
    for (int i = 0; i < g_net.player_count; i++) if (!memcmp(g_net.players[i].uuid, uuid, 16)) return &g_net.players[i];
    return NULL;
}

void skins_for_entity(const Entity *e, PlayerSkin *out) {
    memset(out, 0, sizeof *out);
    uint8_t u[16];
    for (int i = 0; i < 8; i++) {
        u[i] = (uint8_t)((uint64_t)e->uuid_most >> (56 - 8 * i));
        u[8 + i] = (uint8_t)((uint64_t)e->uuid_least >> (56 - 8 * i));
    }
    const NetPlayerInfo *pi = player_info(u);
    out->skin = skins_default(e->uuid_most, e->uuid_least);
    out->slim = skins_default_slim(e->uuid_most, e->uuid_least);
    if (!pi) return;
    out->has_info = 1;
    /* NetworkPlayerInfo: the loaded textures, the default skin of the profile's UUID otherwise */
    int64_t most, least;
    uuid_split(pi->uuid, &most, &least);
    out->skin = skins_default(most, least);
    out->slim = skins_default_slim(most, least);
    const char *s = cached_texture(pi->tex_hash[0], 1);
    if (s) {
        out->skin = s;
        out->slim = pi->skin_slim;   /* skinType from the texture's "model" metadata, "default" without it */
    }
    out->cape = cached_texture(pi->tex_hash[1], 0);
    out->elytra = cached_texture(pi->tex_hash[2], 0);
}

/* TileEntitySkullRenderer: SkinManager.loadSkinFromCache(profile) (the profile's own textures property, unsigned
 * allowed), else DefaultPlayerSkin.getDefaultSkin(EntityPlayer.getUUID(profile)) - the profile's Id, or the offline
 * UUID of its name */
void sv_offline_uuid(const char *name, uint8_t out[16]);   /* server_net.c: UUID.nameUUIDFromBytes("OfflinePlayer:" + name) */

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
                if (ok && skin && skin->type == J_OBJ) skins_texture_hash(json_str(skin, "url", ""), hash);
                json_free(j);
                const char *tex = cached_texture(hash, 1);
                if (tex) return tex;
            }
        }
    }
    uint8_t u[16];
    if (id && uuid_parse(id, u)) {
        int64_t most, least;
        uuid_split(u, &most, &least);
        return skins_default(most, least);
    }
    int blank = 1;   /* StringUtils.isBlank */
    for (const char *c = name; c && *c; c++) if (*c != ' ' && *c != '\t' && *c != '\n' && *c != '\r') blank = 0;
    if (blank) return "textures/entity/steve.png";
    sv_offline_uuid(name, u);
    int64_t most, least;
    uuid_split(u, &most, &least);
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
    uuid_split(uuid, &most, &least);
    const char *s = pi ? cached_texture(pi->tex_hash[0], 1) : NULL;
    return s ? s : skins_default(most, least);
}

/* World.getPlayerEntityByUUID */
Entity *skins_player_by_uuid(World *w, const uint8_t uuid[16]) {
    if (!w) return NULL;
    int64_t most, least;
    uuid_split(uuid, &most, &least);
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
    uuid_split(u, &most, &least);
    return skins_default(most, least);
}

/* tests: whether yggdrasil_session_pubkey.der was found and parsed */
int skins_session_key_ok(void) { return session_pubkey() != NULL; }
