/* textures.c - TextureManager: loads PNG resources into GL textures (cached by resource path). */
#include "textures.h"
#include "assets.h"
#include "util.h"
#include "options.h"   /* gameSettings.anaglyph, read at every upload as TextureUtil.copyToBufferPos does */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* dynamic: pixels a mod gave, not a resource. missing: the resource could not be read, and the entry holds
 * TextureUtil.MISSING_TEXTURE (TextureManager.loadTexture puts it under the location, so the next bind does not look
 * again); the next resource reload tries the file again (onResourceManagerReload drops such entries). The path is
 * the caller's whole string: mods_draw.c builds paths of up to 320 bytes. */
typedef struct { char *path; Texture tex; int dynamic, missing; } TexEntry;
static TexEntry **entries;   /* each entry allocated on its own: a Texture pointer tex_get gave stays valid */
static int entry_count, entry_cap;

/* TextureManager.mapTextureObjects is a HashMap; this was a linear strcmp walk of every texture ever loaded.
 * That is on the path of every tex_bind - a hundred-odd call sites, several of them per HUD element - so with
 * a table of a hundred or so paths of twenty-odd characters it was the most-executed string comparison in the
 * client. Open addressing over the same array, so the entries and the pointers into them do not move. */
#define TEX_INDEX_MIN 64
static int *tex_index;            /* slot -> entry + 1, 0 = empty */
static int tex_index_cap;

static uint32_t tex_hash(const char *s) {
    uint32_t h = 2166136261u;                    /* FNV-1a */
    for (; *s; s++) h = (h ^ (uint8_t)*s) * 16777619u;
    return h;
}

static void tex_index_put(int entry) {
    uint32_t h = tex_hash(entries[entry]->path);
    for (uint32_t i = h & (uint32_t)(tex_index_cap - 1);; i = (i + 1) & (uint32_t)(tex_index_cap - 1))
        if (!tex_index[i]) { tex_index[i] = entry + 1; return; }
}

static void tex_index_grow(void) {
    int want = tex_index_cap ? tex_index_cap : TEX_INDEX_MIN;
    while (want < (entry_count + 1) * 2) want *= 2;
    if (want == tex_index_cap) return;
    free(tex_index);
    tex_index_cap = want;
    tex_index = xcalloc((size_t)tex_index_cap, sizeof *tex_index);
    for (int i = 0; i < entry_count; i++) tex_index_put(i);
}

static TexEntry *tex_lookup(const char *path) {
    if (!tex_index_cap) return NULL;
    uint32_t h = tex_hash(path);
    for (uint32_t i = h & (uint32_t)(tex_index_cap - 1);; i = (i + 1) & (uint32_t)(tex_index_cap - 1)) {
        int e = tex_index[i];
        if (!e) return NULL;
        if (!strcmp(entries[e - 1]->path, path)) return entries[e - 1];
    }
}

/* TextureUtil.MISSING_TEXTURE: 16x16, magenta (0xF800F8) in the top-left and bottom-right quarters, black elsewhere */
static void missing_pixels(uint8_t *px) {
    for (int y = 0; y < 16; y++)
        for (int x = 0; x < 16; x++) {
            int m = !((x < 8) ^ (y < 8));
            uint8_t *p = px + (y * 16 + x) * 4;
            p[0] = m ? 248 : 0; p[1] = 0; p[2] = m ? 248 : 0; p[3] = 255;
        }
}

/* TextureUtil.copyToBufferPos with gameSettings.anaglyph: every pixel through anaglyphColor */
const uint8_t *tex_upload_pixels(const uint8_t *rgba, size_t pixels) {
    static uint8_t *scratch;
    static size_t scratch_cap;
    if (!rgba || !g_options.anaglyph) return rgba;
    if (pixels > scratch_cap) {
        free(scratch);
        scratch = xmalloc(pixels * 4);
        scratch_cap = pixels;
    }
    for (size_t i = 0; i < pixels; i++) {
        const uint8_t *p = rgba + i * 4;
        uint32_t c = (uint32_t)tex_anaglyph_color((uint32_t)p[3] << 24 | (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2]);
        uint8_t *q = scratch + i * 4;
        q[0] = (uint8_t)(c >> 16); q[1] = (uint8_t)(c >> 8); q[2] = (uint8_t)c; q[3] = p[3];
    }
    return scratch;
}

static const Texture *missing(void) {
    static Texture t;
    if (!t.id) {
        uint8_t px[16 * 16 * 4];
        missing_pixels(px);
        t = tex_create(px, 16, 16, 0, 0);
    }
    return &t;
}

/* a location as the engine names it: "textures/x.png" is minecraft's, "realms:textures/x.png" another domain's
 * (ResourceLocation's "domain:path"); a colon after a slash is part of the path */
static const char *tex_ns(const char *path, char *ns, size_t n) {
    const char *c = strchr(path, ':'), *sl = strchr(path, '/');
    if (!c || (sl && sl < c) || (size_t)(c - path) >= n) { snprintf(ns, n, "minecraft"); return path; }
    snprintf(ns, n, "%.*s", (int)(c - path), path);
    return c + 1;
}

static uint8_t *tex_load_png(const char *path, int *w, int *h) {
    char ns[64];
    const char *p = tex_ns(path, ns, sizeof ns);
    return assets_load_png(ns, p, w, h);
}

/* SimpleTexture.loadTexture: the "texture" section of <path>.mcmeta (TextureMetadataSection: blur, clamp) */
static void tex_meta(const char *path, int *blur, int *clamp) {
    *blur = *clamp = 0;
    char ns[64];
    path = tex_ns(path, ns, sizeof ns);
    size_t n = strlen(path) + sizeof ".mcmeta";
    char *meta = xmalloc(n);
    snprintf(meta, n, "%s.mcmeta", path);
    size_t len;
    uint8_t *data = assets_load(ns, meta, &len);
    free(meta);
    if (!data) return;
    JVal *root = json_parse((const char *)data);
    free(data);
    const JVal *t = root ? json_get(root, "texture") : NULL;
    if (t && t->type == J_OBJ) {
        *blur = json_bool(t, "blur", 0);
        *clamp = json_bool(t, "clamp", 0);
    }
    json_free(root);
}

static void tex_apply_meta(int blur, int clamp) {
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, blur ? GL_LINEAR : GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, blur ? GL_LINEAR : GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, clamp ? GL_CLAMP : GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, clamp ? GL_CLAMP : GL_REPEAT);
}

Texture tex_create(const uint8_t *rgba, int w, int h, int blur, int clamp) {
    Texture t = {0};
    GLuint id;
    glGenTextures(1, &id);
    glBindTexture(GL_TEXTURE_2D, id);
    tex_apply_meta(blur, clamp);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, tex_upload_pixels(rgba, (size_t)w * (size_t)h));
    t.id = id; t.w = w; t.h = h;
    return t;
}

void tex_update(Texture *t, const uint8_t *rgba) {
    glBindTexture(GL_TEXTURE_2D, t->id);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, t->w, t->h, GL_RGBA, GL_UNSIGNED_BYTE, tex_upload_pixels(rgba, (size_t)t->w * (size_t)t->h));
}

static TexEntry *tex_add(const char *path, Texture t);

const Texture *tex_get(const char *path) {
    TexEntry *hit = tex_lookup(path);
    if (hit) return &hit->tex;
    int w, h;
    uint8_t *px = tex_load_png(path, &w, &h);
    if (!px) {   /* TextureManager.loadTexture: MISSING_TEXTURE stored under the location */
        log_warn("missing texture %s", path);
        TexEntry *e = tex_add(path, *missing());
        e->missing = 1;
        return &e->tex;
    }
    int blur, clamp;
    tex_meta(path, &blur, &clamp);
    Texture t = tex_create(px, w, h, blur, clamp);
    free(px);
    return &tex_add(path, t)->tex;
}

/* a new entry for path, holding t */
static TexEntry *tex_add(const char *path, Texture t) {
    if (entry_count == entry_cap) {
        entry_cap = entry_cap ? entry_cap * 2 : 32;
        entries = xrealloc(entries, sizeof(TexEntry *) * (size_t)entry_cap);
    }
    entries[entry_count] = xcalloc(1, sizeof(TexEntry));
    entries[entry_count]->path = xstrdup(path);
    entries[entry_count]->tex = t;
    entries[entry_count]->dynamic = 0;
    entries[entry_count]->missing = 0;
    entry_count++;
    int was = tex_index_cap;
    tex_index_grow();                            /* rehashes every entry, but only when the table has to double */
    if (tex_index_cap == was) tex_index_put(entry_count - 1);
    return entries[entry_count - 1];
}

void tex_bind(const char *path) { glBindTexture(GL_TEXTURE_2D, tex_get(path)->id); }

/* TextureManager.onResourceManagerReload: every loaded texture is read again from the current resource stack, in
 * place (same GL name and Texture pointer), falling back to the missing-texture checkerboard */
void tex_reload_all(void) {
    for (int i = 0; i < entry_count; i++) {
        Texture *t = &entries[i]->tex;
        if (entries[i]->dynamic) continue;             /* a DynamicTexture is no resource: it stays as its owner set it */
        int w, h;
        uint8_t *px = tex_load_png(entries[i]->path, &w, &h);
        uint8_t checker[16 * 16 * 4];
        if (entries[i]->missing) {
            /* the MISSING_TEXTURE entry is dropped and the next bind loads the location afresh: here at once, into
             * a GL name of its own (the entry and its Texture pointer stay) */
            if (!px) { log_warn("missing texture %s", entries[i]->path); continue; }
            glGenTextures(1, &t->id);
            entries[i]->missing = 0;
        }
        if (!px) {
            log_warn("missing texture %s", entries[i]->path);
            missing_pixels(checker);
            w = h = 16;
        }
        glBindTexture(GL_TEXTURE_2D, t->id);
        {   /* the .mcmeta of the pack now in use */
            int blur, clamp;
            tex_meta(entries[i]->path, &blur, &clamp);
            tex_apply_meta(blur, clamp);
        }
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, tex_upload_pixels(px ? px : checker, (size_t)w * (size_t)h));
        t->w = w;
        t->h = h;
        free(px);
    }
}

uint8_t *tex_pixels(const char *path, int *w, int *h) { return tex_load_png(path, w, h); }

GLuint tex_dynamic_name(const char *path) {
    TexEntry *e = tex_lookup(path);
    if (e && e->missing) {   /* never hand out the shared MISSING_TEXTURE's name for a mod to fill */
        glGenTextures(1, &e->tex.id);
        e->tex.w = e->tex.h = 0;
        e->missing = 0;
        e->dynamic = 1;
    }
    if (!e) {
        Texture t = {0};
        glGenTextures(1, &t.id);
        e = tex_add(path, t);
        e->dynamic = 1;
    }
    return e->tex.id;
}

/* DynamicTexture.updateDynamicTexture / TextureUtil.uploadTexture / a mod's own TextureMap (JEI's GUI sprites): a
 * texture of a mod's own pixels under a name (TextureManager.getDynamicTextureLocation's "dynamic/<name>_<n>"), made
 * or replaced in place, and left as it is when the resources reload; tex_bind finds it. rgba is w*h*4 bytes. */
void tex_set_pixels(const char *path, const uint8_t *rgba, int w, int h) {
    TexEntry *e = tex_lookup(path);
    if (w <= 0 || h <= 0 || !rgba) return;
    if (e && e->missing) {   /* a location that held MISSING_TEXTURE gets a texture of its own */
        glGenTextures(1, &e->tex.id);
        glBindTexture(GL_TEXTURE_2D, e->tex.id);
        tex_apply_meta(0, 0);
        e->tex.w = e->tex.h = 0;
        e->missing = 0;
    }
    if (e && e->tex.w == w && e->tex.h == h) { tex_update(&e->tex, rgba); e->dynamic = 1; return; }
    if (e) {
        glBindTexture(GL_TEXTURE_2D, e->tex.id);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, tex_upload_pixels(rgba, (size_t)w * (size_t)h));
        e->tex.w = w; e->tex.h = h; e->dynamic = 1;
        return;
    }
    tex_add(path, tex_create(rgba, w, h, 0, 0))->dynamic = 1;
}
