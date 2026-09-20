/* textures.c - TextureManager: loads PNG resources into GL textures (cached by resource path). */
#include "textures.h"
#include "assets.h"
#include "util.h"
#include <stdlib.h>
#include <string.h>

typedef struct { char path[128]; Texture tex; } TexEntry;
static TexEntry *entries;
static int entry_count, entry_cap;

/* TextureUtil.MISSING_TEXTURE: 16x16, magenta (0xF800F8) in the top-left and bottom-right quarters, black elsewhere */
static void missing_pixels(uint8_t *px) {
    for (int y = 0; y < 16; y++)
        for (int x = 0; x < 16; x++) {
            int m = !((x < 8) ^ (y < 8));
            uint8_t *p = px + (y * 16 + x) * 4;
            p[0] = m ? 248 : 0; p[1] = 0; p[2] = m ? 248 : 0; p[3] = 255;
        }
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

/* SimpleTexture.loadTexture: the "texture" section of <path>.mcmeta (TextureMetadataSection: blur, clamp) */
static void tex_meta(const char *path, int *blur, int *clamp) {
    *blur = *clamp = 0;
    char meta[160];
    snprintf(meta, sizeof meta, "%s.mcmeta", path);
    size_t len;
    uint8_t *data = assets_load("minecraft", meta, &len);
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
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    t.id = id; t.w = w; t.h = h;
    return t;
}

void tex_update(Texture *t, const uint8_t *rgba) {
    glBindTexture(GL_TEXTURE_2D, t->id);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, t->w, t->h, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
}

const Texture *tex_get(const char *path) {
    for (int i = 0; i < entry_count; i++) if (!strcmp(entries[i].path, path)) return &entries[i].tex;
    int w, h;
    uint8_t *px = assets_load_png("minecraft", path, &w, &h);
    if (!px) { log_warn("missing texture %s", path); return missing(); }
    int blur, clamp;
    tex_meta(path, &blur, &clamp);
    Texture t = tex_create(px, w, h, blur, clamp);
    free(px);
    if (entry_count == entry_cap) {
        entry_cap = entry_cap ? entry_cap * 2 : 32;
        entries = xrealloc(entries, sizeof(TexEntry) * (size_t)entry_cap);
    }
    snprintf(entries[entry_count].path, sizeof entries[entry_count].path, "%s", path);
    entries[entry_count].tex = t;
    return &entries[entry_count++].tex;
}

void tex_bind(const char *path) { glBindTexture(GL_TEXTURE_2D, tex_get(path)->id); }

/* TextureManager.onResourceManagerReload: every loaded texture is read again from the current resource stack, in
 * place (same GL name and Texture pointer), falling back to the missing-texture checkerboard */
void tex_reload_all(void) {
    for (int i = 0; i < entry_count; i++) {
        Texture *t = &entries[i].tex;
        int w, h;
        uint8_t *px = assets_load_png("minecraft", entries[i].path, &w, &h);
        uint8_t checker[16 * 16 * 4];
        if (!px) {
            log_warn("missing texture %s", entries[i].path);
            missing_pixels(checker);
            w = h = 16;
        }
        glBindTexture(GL_TEXTURE_2D, t->id);
        {   /* the .mcmeta of the pack now in use */
            int blur, clamp;
            tex_meta(entries[i].path, &blur, &clamp);
            tex_apply_meta(blur, clamp);
        }
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, px ? px : checker);
        t->w = w;
        t->h = h;
        free(px);
    }
}

uint8_t *tex_pixels(const char *path, int *w, int *h) { return assets_load_png("minecraft", path, w, h); }
