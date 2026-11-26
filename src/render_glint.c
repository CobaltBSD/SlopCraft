/* render_glint.c - the enchantment glint (RenderItem.renderEffect) and Item.hasEffect for GUI, held and dropped items. */
#include "render.h"
#include "render_shader.h"
#include "model.h"
#include "item.h"
#include "textures.h"
#include "assets.h"     /* assets_generation */
#include "platform.h"
#include "util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Item.hasEffect with the ItemAppleGold / ItemEnchantedBook / ItemEndCrystal / ItemExpBottle / ItemPotion /
 * ItemSimpleFoiled (nether star) overrides */
int item_has_effect(const ItemStack *st) {
    if (!st || st->id <= 0 || st->count <= 0) return 0;
    if (st->tag) {
        Nbt *ench = nbt_get(st->tag, "ench");
        if (ench && ench->count > 0) return 1;
    }
    switch (st->id) {
    case 322: return st->damage > 0;                        /* enchanted golden apple */
    case 387: case 403: case 426: case 384: case 399: return 1;   /* written book, enchanted book, end crystal, bottle o' enchanting, nether star */
    case 373: case 438: case 441: {                         /* potions: any effect */
        if (!st->tag) return 0;
        Nbt *custom = nbt_get(st->tag, "CustomPotionEffects");
        if (custom && custom->count > 0) return 1;
        const char *p = nbt_string(st->tag, "Potion", "");
        if (!strncmp(p, "minecraft:", 10)) p += 10;
        return *p && strcmp(p, "empty") && strcmp(p, "water") && strcmp(p, "mundane") && strcmp(p, "thick") && strcmp(p, "awkward");
    }
    default: return 0;
    }
}

/* The glint is blended with glBlendFunc(GL_SRC_COLOR, GL_ONE): the framebuffer gains (texel * colour)^2 per channel.
 * That source factor is OpenGL 1.4 (or NV_blend_square), and with it the glint is drawn exactly so (render_glint_begin).
 * OpenGL 1.1 (GDI Generic) has no GL_SRC_COLOR source factor, but (texel * colour)^2 = texel^2 * colour^2, so the same sum
 * is drawn with GL_ONE, GL_ONE from a copy of the texture whose RGB channels are squared, tinted by the squared
 * colour. The copy is filtered linearly like the original (enchanted_item_glint.png.mcmeta: blur), so between texels
 * it interpolates the squares instead of squaring the interpolation: at most a quarter of the squared difference of
 * two neighbouring texels brighter, plus the 8-bit rounding of texel^2. */
void render_bind_glint_squared(void) {
    static Texture t;
    static int t_gen = -1;
    if (t.id && t_gen != assets_generation()) {   /* [gui] resource packs changed */
        GLuint old = t.id;
        glDeleteTextures(1, &old);
        t.id = 0;
    }
    if (!t.id) {
        t_gen = assets_generation();
        int w, h;
        uint8_t *px = tex_pixels("textures/misc/enchanted_item_glint.png", &w, &h);
        if (!px) { tex_bind("textures/misc/enchanted_item_glint.png"); return; }
        for (int i = 0; i < w * h; i++)
            for (int c = 0; c < 3; c++) px[i * 4 + c] = (uint8_t)((px[i * 4 + c] * px[i * 4 + c] + 127) / 255);
        t = tex_create(px, w, h, 1, 0);
        free(px);
    }
    glBindTexture(GL_TEXTURE_2D, t.id);
}

/* RenderItem.renderEffect / LayerArmorBase.renderEnchantedGlint: binds the glint and sets the blend; returns 1 when
 * the caller must square its colour (the OpenGL 1.1 path above) */
int render_glint_begin(void) {
    if (gl_caps()->blend_square) {
        tex_bind("textures/misc/enchanted_item_glint.png");
        glBlendFunc(GL_SRC_COLOR, GL_ONE);
        return 0;
    }
    render_bind_glint_squared();
    glBlendFunc(GL_ONE, GL_ONE);
    return 1;
}

static void glint_pass(const BakedModel *m, double period_ms, float direction, float rotation, int squared) {
    long long now = (long long)(plat_time() * 1000.0);
    float f = (float)(now % (long long)period_ms) / (float)period_ms / 8.0f;
    glMatrixMode(GL_TEXTURE);
    glPushMatrix();
    glScalef(8.0f, 8.0f, 8.0f);
    glTranslatef(direction * f, 0.0f, 0.0f);
    glRotatef(rotation, 0.0f, 0.0f, 1.0f);
    glMatrixMode(GL_MODELVIEW);
    /* renderModel(model, -8372020): colour 0x8040CC, squared for the squared texture */
    float r = 128.0f / 255.0f, g = 64.0f / 255.0f, b = 204.0f / 255.0f;
    if (squared) { r *= r; g *= g; b *= b; }
    glColor4f(r, g, b, 1.0f);
    glBegin(GL_QUADS);
    for (int i = 0; i < m->quad_count; i++) {
        const BakedQuad *q = &m->quads[i];
        for (int v = 0; v < 4; v++) {
            glTexCoord2f(q->uv[v][0], q->uv[v][1]);
            glVertex3f(q->pos[v][0], q->pos[v][1], q->pos[v][2]);
        }
    }
    glEnd();
    glMatrixMode(GL_TEXTURE);
    glPopMatrix();
    glMatrixMode(GL_MODELVIEW);
}

/* RenderItem.renderEffect: call right after drawing the item model with the same modelview */
void render_item_glint(const BakedModel *m) {
    if (!m || m->quad_count <= 0) return;
    GLboolean lighting = glIsEnabled(GL_LIGHTING), blend = glIsEnabled(GL_BLEND);
    glDepthMask(GL_FALSE);
    glDepthFunc(GL_EQUAL);
    glDisable(GL_LIGHTING);
    glEnable(GL_BLEND);
    int squared = render_glint_begin();
    glint_pass(m, 3000.0, 1.0f, -50.0f, squared);
    glint_pass(m, 4873.0, -1.0f, 10.0f, squared);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    if (!blend) glDisable(GL_BLEND);
    if (lighting) glEnable(GL_LIGHTING);
    glDepthFunc(GL_LEQUAL);
    glDepthMask(GL_TRUE);
    glBindTexture(GL_TEXTURE_2D, g_block_atlas.gl_texture);
    glColor4f(1, 1, 1, 1);
}
