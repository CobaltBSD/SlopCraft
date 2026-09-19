/* textures.c - TextureManager: loads PNG resources into GL textures (cached by resource path). */
#include "textures.h"
#include "assets.h"
#include "util.h"
#include <stdlib.h>
#include <string.h>

typedef struct { char path[128]; Texture tex; } TexEntry;
static TexEntry *entries;
static int entry_count, entry_cap;

static const Texture *missing(void) {
    static Texture t;
    if (!t.id) {
        uint8_t px[16 * 16 * 4];
        for (int y = 0; y < 16; y++)
            for (int x = 0; x < 16; x++) {
                int m = (x < 8) ^ (y < 8);
                uint8_t *p = px + (y * 16 + x) * 4;
                p[0] = m ? 248 : 0; p[1] = 0; p[2] = m ? 248 : 0; p[3] = 255;
            }
        t = tex_create(px, 16, 16, 0, 0);
    }
    return &t;
}

Texture tex_create(const uint8_t *rgba, int w, int h, int blur, int clamp) {
    Texture t = {0};
    GLuint id;
    glGenTextures(1, &id);
    glBindTexture(GL_TEXTURE_2D, id);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, blur ? GL_LINEAR : GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, blur ? GL_LINEAR : GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, clamp ? GL_CLAMP : GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, clamp ? GL_CLAMP : GL_REPEAT);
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
    int blur = strstr(path, "misc/") || strstr(path, "environment/clouds") ? 0 : 0;
    Texture t = tex_create(px, w, h, blur, 0);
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

uint8_t *tex_pixels(const char *path, int *w, int *h) { return assets_load_png("minecraft", path, w, h); }
