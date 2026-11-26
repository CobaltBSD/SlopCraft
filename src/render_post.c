/* render_post.c - net.minecraft.client.shader.ShaderGroup for EntityRenderer.loadEntityShader: the post-processing
 * views of a spectator looking through a creeper (shaders/post/creeper.json), a spider (spider.json) or an enderman
 * (invert.json).
 *
 * Where the driver has framebuffers and GLSL (OpenGlHelper.shadersSupported) the group is vanilla's own: the JSON
 * and the programs are loaded and run by render_shader.c exactly as ShaderGroup does. Vanilla shows nothing at all
 * without them, and neither does normal mode; under --ultrafps the OpenGL 1.1 fallback runs the same passes on the CPU
 * instead: the finished world image (hand included, before the GUI, like updateCameraAndRender) is read back with
 * glReadPixels, every pass of the JSON chain is evaluated per pixel with the same float arithmetic as its GLSL
 * program (blur.fsh, color_convolve.fsh, bits.fsh, spiderclip.fsh with rotscale.vsh, invert.fsh, blit.fsh), each target
 * is stored as 8-bit RGBA like the RGBA8 framebuffers vanilla renders into (clamped and rounded), and the result goes
 * back with glDrawPixels. Targets are
 * sampled like the framebuffer textures: nearest filtering, clamped coordinates. Where a GPU's own rounding of a
 * coordinate that lands exactly on a texel edge decides the texel (the mosaic of bits.fsh), the mathematically exact
 * texel is used.
 *
 * Minecraft.setRenderViewEntity loads the entity's shader, the perspective key reloads it in first person and drops it
 * in third person, and F4 (switchUseShader) turns a loaded shader on and off. The Super Secret Settings list
 * (EntityRenderer.SHADERS_TEXTURES) has no caller in 1.12.2. */
#include "render.h"
#include "render_world.h"
#include "render_shader.h"
#include "assets.h"     /* assets_generation */
#include "entity.h"
#include "util.h"
#include "ultrafps.h"   /* the CPU fallback is UltraFPS's */
#include <stdlib.h>
#include <string.h>
#include <math.h>

enum { POST_NONE, POST_CREEPER, POST_SPIDER, POST_INVERT, POST_CUSTOM };
static char post_custom[256];   /* EntityRenderer.loadShader's location for POST_CUSTOM ("ns:shaders/post/x.json") */

static int post_kind;          /* EntityRenderer.shaderGroup (by kind) */
static int post_use = 1;       /* EntityRenderer.useShader */
static int post_entity_id = -1;

typedef struct { int w, h; uint8_t *px; } Target;   /* RGBA8, row 0 at the bottom like a GL framebuffer */

static void target_size(Target *t, int w, int h) {
    if (t->w == w && t->h == h && t->px) return;
    free(t->px);
    t->w = w; t->h = h;
    t->px = xcalloc((size_t)w * (size_t)h, 4);
}

static Target t_main, t_swap, t_temp, t_large, t_small;

/* float -> UNORM8 as a colour attachment stores it: clamp to [0, 1], round to nearest */
static uint8_t unorm8(float f) {
    if (!(f > 0.0f)) return 0;
    if (f >= 1.0f) return 255;
    return (uint8_t)(f * 255.0f + 0.5f);
}

/* texture2D with GL_NEAREST and GL_CLAMP: the texel under the clamped coordinate */
static void sample(const Target *t, float u, float v, float out[4]) {
    int x = (int)floorf(u * (float)t->w), y = (int)floorf(v * (float)t->h);
    if (x < 0) x = 0;
    if (x >= t->w) x = t->w - 1;
    if (y < 0) y = 0;
    if (y >= t->h) y = t->h - 1;
    const uint8_t *p = t->px + ((size_t)y * (size_t)t->w + (size_t)x) * 4;
    for (int i = 0; i < 4; i++) out[i] = (float)p[i] / 255.0f;
}

static void put(Target *t, int x, int y, const float c[4]) {
    uint8_t *p = t->px + ((size_t)y * (size_t)t->w + (size_t)x) * 4;
    for (int i = 0; i < 4; i++) p[i] = unorm8(c[i]);
}

/* the varying texCoord of blit.vsh / sobel.vsh at a pixel centre (Position runs top-down, texCoord.y is flipped) */
static float tc_u(int x, int w) { return (float)((double)x + 0.5) / (float)w; }
static float tc_v(int y, int h) { return 1.0f - (float)((double)(h - 1 - y) + 0.5) / (float)h; }

/* blur.fsh: box average of 2 Radius + 1 texels along BlurDir (the offsets are whole texels, clamped at the edges),
 * alpha = the (clamped) sum of the alphas. The byte sums are exact; dividing them once gives the same 8-bit result as
 * the shader's float accumulation, since an average of 31 or 15 bytes is never within float error of a rounding
 * boundary. */
static void pass_blur(const Target *in, Target *out, int horizontal, int radius) {
    int w = in->w, h = in->h;
    target_size(out, w, h);
    float n = (float)(radius * 2 + 1);
    int len = horizontal ? w : h, lines = horizontal ? h : w;
    for (int l = 0; l < lines; l++)
        for (int k = 0; k < len; k++) {
            int acc[4] = {0, 0, 0, 0};
            for (int r = -radius; r <= radius; r++) {
                int j = k + r;
                if (j < 0) j = 0;
                if (j >= len) j = len - 1;
                int x = horizontal ? j : l, y = horizontal ? l : j;
                const uint8_t *p = in->px + ((size_t)y * (size_t)w + (size_t)x) * 4;
                for (int i = 0; i < 4; i++) acc[i] += p[i];
            }
            float c[4] = {(float)acc[0] / 255.0f / n, (float)acc[1] / 255.0f / n, (float)acc[2] / 255.0f / n,
                          (float)acc[3] / 255.0f};
            put(out, horizontal ? k : l, horizontal ? l : k, c);
        }
}

/* spiderclip.fsh with rotscale.vsh: the diffuse image rotated / scaled into a lens, the blur outside the scissor and
 * faded in towards the vignette edges */
static void pass_spider(const Target *in, const Target *blur, Target *out, float sx, float sy, float ox, float oy,
                        float rot, const float sc[4], const float vg[4]) {
    int w = in->w, h = in->h;
    target_size(out, w, h);
    float rad = rot * 0.0174532925f, co = cosf(rad), si = sinf(rad);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            float u = tc_u(x, w), v = tc_v(y, h);
            float ru = u * co - v * si, rv = v * co + u * si;
            float su = ru * sx + ox, sv = rv * sy + oy;
            float st[4], bt[4], o[4];
            sample(in, su, sv, st);
            sample(blur, u, v, bt);
            memcpy(o, st, sizeof o);
            if (su < sc[0]) memcpy(o, bt, sizeof o);
            if (sv < sc[1]) memcpy(o, bt, sizeof o);
            if (su > sc[2]) memcpy(o, bt, sizeof o);
            if (sv > sc[3]) memcpy(o, bt, sizeof o);
#define MIXB(t) do { float k_ = (t); for (int i = 0; i < 4; i++) o[i] = bt[i] * (1.0f - k_) + o[i] * k_; } while (0)
            if (su < vg[0]) MIXB((sc[0] - su) / (sc[0] - vg[0]));
            if (sv < vg[1]) MIXB((sc[1] - sv) / (sc[1] - vg[1]));
            if (su > vg[2]) MIXB((sc[2] - su) / (sc[2] - vg[2]));
            if (sv > vg[3]) MIXB((sc[3] - sv) / (sc[3] - vg[3]));
#undef MIXB
            o[3] = 1.0f;
            put(out, x, y, o);
        }
}

/* the creeper's color_convolve.fsh (grey into green: RedMatrix 0, GreenMatrix (0.3, 0.59, 0.11), BlueMatrix 0,
 * saturation 1.8) */
static void pass_convolve(const Target *in, Target *out) {
    int w = in->w, h = in->h;
    target_size(out, w, h);
    const float gray[3] = {0.3f, 0.59f, 0.11f};
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            float c[4];
            sample(in, tc_u(x, w), tc_v(y, h), c);
            float g = c[0] * 0.3f + c[1] * 0.59f + c[2] * 0.11f;
            float oc[3] = {0.0f, g, 0.0f};
            float luma = oc[0] * gray[0] + oc[1] * gray[1] + oc[2] * gray[2];
            float o[4];
            for (int i = 0; i < 3; i++) o[i] = (oc[i] - luma) * 1.8f + luma;
            o[3] = 1.0f;
            put(out, x, y, o);
        }
}

/* bits.fsh with Resolution 16, MosaicSize 4 (saturation 1.5): each 4x4 block shows its corner pixel posterised */
static void pass_bits(const Target *in, Target *out) {
    int w = in->w, h = in->h;
    target_size(out, w, h);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            /* texCoord - fract(texCoord * InSize / 4) / (InSize / 4) is the block's corner: pixel (x - x % 4) and, with
             * texCoord.y counted from the bottom, row (y - y % 4) */
            float c[4];
            sample(in, ((float)(x - x % 4) + 0.5f) / (float)w, ((float)(y - y % 4) + 0.5f) / (float)h, c);
            float f[3];
            for (int i = 0; i < 3; i++) {
                float t = c[i] * 16.0f;
                f[i] = c[i] - (t - floorf(t)) / 16.0f;
            }
            float luma = f[0] * 0.3f + f[1] * 0.59f + f[2] * 0.11f;
            float o[4];
            for (int i = 0; i < 3; i++) o[i] = luma + (f[i] - luma) * 1.5f;
            o[3] = 1.0f;
            put(out, x, y, o);
        }
}

/* invert.fsh (InverseAmount 0.8) */
static void pass_invert(const Target *in, Target *out) {
    int w = in->w, h = in->h;
    target_size(out, w, h);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            float c[4], o[4];
            sample(in, tc_u(x, w), tc_v(y, h), c);
            for (int i = 0; i < 3; i++) o[i] = c[i] * (1.0f - 0.8f) + (1.0f - c[i]) * 0.8f;
            o[3] = 1.0f;
            put(out, x, y, o);
        }
}

/* blit.fsh (texel * ColorModulate) blended SRC_ALPHA / ONE_MINUS_SRC_ALPHA onto the destination */
static void pass_blit(const Target *in, Target *out, const float mod[4]) {
    int w = in->w, h = in->h;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            float c[4], d[4], o[4];
            sample(in, tc_u(x, w), tc_v(y, h), c);
            for (int i = 0; i < 4; i++) c[i] *= mod[i];
            const uint8_t *dp = out->px + ((size_t)y * (size_t)w + (size_t)x) * 4;
            for (int i = 0; i < 4; i++) d[i] = (float)dp[i] / 255.0f;
            for (int i = 0; i < 4; i++) o[i] = c[i] * c[3] + d[i] * (1.0f - c[3]);
            put(out, x, y, o);
        }
}

/* EntityRenderer.loadEntityShader */
static int kind_for(const Entity *e) {
    if (!e) return POST_NONE;
    if (entity_is_type(e, "creeper")) return POST_CREEPER;
    if (entity_is_type(e, "spider") || entity_is_type(e, "cave_spider")) return POST_SPIDER;   /* EntitySpider */
    if (entity_is_type(e, "enderman")) return POST_INVERT;
    return POST_NONE;
}

static ShaderGroup *post_group;   /* EntityRenderer.shaderGroup on the GLSL path */
static int post_group_kind = POST_NONE;
static char post_group_custom[256];   /* the location post_group was loaded from, for POST_CUSTOM */

void post_load_entity_shader(const Entity *e) {
    post_kind = kind_for(e);
    if (post_kind != POST_NONE) post_use = 1;   /* loadShader: useShader = true */
}

/* EntityRenderer.loadShader: the group for the current kind, made on first use and again after a change */
static ShaderGroup *gpu_group(int w, int h) {
    static int gen = -1;
    /* EntityRenderer.onResourceManagerReload: the group is deleted and loaded again from the new resources */
    if (gen != assets_generation()) { gen = assets_generation(); post_group_kind = -1; }
    if (post_group_kind != post_kind || (post_kind == POST_CUSTOM && strcmp(post_group_custom, post_custom))) {
        sg_free(post_group);
        post_group = NULL;
        post_group_kind = post_kind;
        snprintf(post_group_custom, sizeof post_group_custom, "%s", post_custom);
        static const char *const PATH[4] = {NULL, "shaders/post/creeper.json", "shaders/post/spider.json",
                                            "shaders/post/invert.json"};
        if (post_kind != POST_NONE) post_group = sg_load(post_kind == POST_CUSTOM ? post_custom : PATH[post_kind], w, h);
        /* a mod's group that failed to load: vanilla's loadShader logs it and keeps none (useShader false) */
        if (!post_group && post_kind == POST_CUSTOM) post_kind = post_group_kind = POST_NONE;
    }
    sg_resize(post_group, w, h);
    return post_group;
}

void post_switch_use_shader(void) { post_use = !post_use; }   /* F4 */

/* EntityRenderer.loadShader(location), a mod's (Ice and Fire's): the group of that location where the context has
 * framebuffers and GLSL, loaded with the next frame; vanilla's three spectator views are also the CPU fallback's, and
 * any other is nothing without GLSL, as on a card without shaders (OpenGlHelper.isFramebufferEnabled) [fgmisc] */
static const char *const POST_LOCATION[4] = {NULL, "minecraft:shaders/post/creeper.json", "minecraft:shaders/post/spider.json",
                                             "minecraft:shaders/post/invert.json"};
int post_load_shader(const char *location) {
    if (!location || !location[0]) return 0;
    for (int k = POST_CREEPER; k <= POST_INVERT; k++)
        if (!strcmp(location, POST_LOCATION[k])) { post_kind = k; post_use = 1; return 1; }
    if (!sg_supported()) return 0;
    snprintf(post_custom, sizeof post_custom, "%s", location);
    post_kind = POST_CUSTOM;
    post_use = 1;
    return 1;
}

/* EntityRenderer.stopUseShader: the group deleted (with the next frame's group check) */
void post_stop_shader(void) { post_kind = POST_NONE; }

/* ShaderGroup.getShaderGroupName of EntityRenderer's group: its location, NULL with none */
const char *post_shader_name(void) {
    if (post_kind == POST_CUSTOM) return post_custom;
    return post_kind > POST_NONE && post_kind <= POST_INVERT ? POST_LOCATION[post_kind] : NULL;
}
int  post_active(void) { return post_kind != POST_NONE && post_use; }

/* Minecraft.setRenderViewEntity: a changed view entity loads its shader */
void post_view_entity(const Entity *e) {
    int id = e ? e->id : -1;
    if (id == post_entity_id) return;
    post_entity_id = id;
    post_load_entity_shader(e);
}

/* ShaderGroup.render on the finished world image */
void post_apply(int w, int h, float partial) {
    if (!post_active() || w <= 0 || h <= 0) return;
    if (sg_supported()) {
        /* EntityRenderer.updateCameraAndRender: the texture matrix pushed as identity around shaderGroup.render,
         * then mc.getFramebuffer().bindFramebuffer(true) */
        ShaderGroup *g = gpu_group(w, h);
        if (!g) return;                          /* loadShader failed: vanilla logs it and shows the plain view */
        glPushAttrib(GL_ALL_ATTRIB_BITS);
        glMatrixMode(GL_TEXTURE);
        glPushMatrix();
        glLoadIdentity();
        sg_render(g, partial);
        glMatrixMode(GL_TEXTURE);
        glPopMatrix();
        glMatrixMode(GL_MODELVIEW);
        sg_target_bind(g, SG_MAIN, 1);
        glPopAttrib();
        return;
    }
    /* The CPU passes below stand in for the GLSL ones only under --ultrafps on a GL without framebuffers or shaders,
     * where vanilla shows the plain view (OpenGlHelper.shadersSupported is false: no group is ever loaded) - and so
     * does normal mode. With them there but "Use FBOs" off, vanilla's groups have no framebuffers to draw through and
     * nothing of them shows: so here, in both modes. */
    if (!g_ultrafps || (gl_caps()->shaders && !getenv("SC_NO_SHADERS"))) return;
    target_size(&t_main, w, h);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, t_main.px);
    static const float one[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    switch (post_kind) {
    case POST_INVERT:
        pass_invert(&t_main, &t_swap);
        pass_blit(&t_swap, &t_main, one);
        break;
    case POST_CREEPER:
        pass_convolve(&t_main, &t_swap);
        pass_bits(&t_swap, &t_main);
        break;
    case POST_SPIDER: {
        static const float full[4] = {0.0f, 0.0f, 1.0f, 1.0f}, v0[4] = {0.1f, 0.1f, 0.9f, 0.9f};
        static const float sc1[4] = {0.21f, 0.0f, 0.79f, 1.0f}, v1[4] = {0.31f, 0.1f, 0.69f, 0.9f};
        static const float mod[4] = {1.0f, 0.8f, 0.8f, 1.0f};
        pass_blur(&t_main, &t_temp, 1, 15);
        pass_blur(&t_temp, &t_large, 0, 15);
        pass_blur(&t_main, &t_temp, 1, 7);
        pass_blur(&t_temp, &t_small, 0, 7);
        pass_spider(&t_main, &t_large, &t_temp, 1.25f, 2.0f, -0.125f, -0.1f, 0.0f, full, v0);
        pass_spider(&t_small, &t_temp, &t_swap, 2.35f, 4.2f, -1.1f, -1.5f, -45.0f, sc1, v1);
        pass_spider(&t_small, &t_swap, &t_temp, 2.35f, 4.2f, 0.45f, -4.45f, 45.0f, sc1, v1);
        pass_spider(&t_small, &t_temp, &t_swap, 2.35f, 2.35f, -0.385f, -1.29f, 0.0f, full, v1);
        pass_spider(&t_small, &t_swap, &t_temp, 2.35f, 2.35f, -0.965f, -1.29f, 0.0f, full, v1);
        pass_blit(&t_temp, &t_main, mod);
        break;
    }
    default:
        return;
    }
    /* back into the framebuffer as it is */
    glPushAttrib(GL_ENABLE_BIT | GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_TRANSFORM_BIT | GL_VIEWPORT_BIT);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_ALPHA_TEST);
    glDisable(GL_FOG);
    glDisable(GL_LIGHTING);
    glDisable(GL_TEXTURE_2D);
    glDepthMask(GL_FALSE);
    glViewport(0, 0, w, h);
    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glLoadIdentity();
    glOrtho(0.0, (double)w, 0.0, (double)h, -1.0, 1.0);
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glLoadIdentity();
    glRasterPos2i(0, 0);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelZoom(1.0f, 1.0f);
    glDrawPixels(w, h, GL_RGBA, GL_UNSIGNED_BYTE, t_main.px);
    glPopMatrix();
    glMatrixMode(GL_PROJECTION);
    glPopMatrix();
    glMatrixMode(GL_MODELVIEW);
    glPopAttrib();   /* (GL_DEPTH_BUFFER_BIT: the depth mask as it was) */
}
