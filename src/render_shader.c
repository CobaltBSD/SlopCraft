/* render_shader.c - OpenGlHelper's capability detection and the post-processing classes of
 * net.minecraft.client.shader: Framebuffer, ShaderGroup, Shader, ShaderManager / ShaderLoader / ShaderLinkHelper,
 * ShaderUniform and net.minecraft.client.util.JsonBlendingMode.
 *
 * Everything past OpenGL 1.1 is resolved at run time through plat_gl_proc, as the chunk renderer does: framebuffer
 * objects (OpenGL 3.0, ARB_framebuffer_object or EXT_framebuffer_object), GLSL (OpenGL 2.0 or the three ARB shader
 * extensions), glBlendEquation and glBlendFuncSeparate (OpenGL 1.4). OpenGlHelper.shadersSupported needs all of it;
 * without it sg_supported() is 0 and the callers keep their OpenGL 1.1 paths (render_post.c's CPU passes, the stencil
 * outline in render_mobs.c).
 *
 * The group and program definitions are vanilla's own resources (shaders/post/NAME.json, shaders/program/NAME.json, .vsh,
 * .fsh), read through the resource packs like any other asset. "minecraft:main" - Minecraft.getFramebuffer() in
 * vanilla - is the window's framebuffer here, since the world is drawn straight into it: a pass that reads it gets a
 * copy of the back buffer taken just then (glCopyTexSubImage2D into a texture of the same RGBA8 format and NEAREST /
 * CLAMP sampling as a Framebuffer's), and a pass that writes it clears and draws into framebuffer 0. */
#include "render_shader.h"
#include "render.h"
#include "assets.h"
#include "options.h"
#include "platform.h"
#include "textures.h"
#include "util.h"
#include <stdlib.h>
#include <string.h>
#include <stddef.h>

#define SC_RGBA8                0x8058
#define SC_CLAMP                0x2900
#define SC_TEXTURE0             0x84C0
#define SC_FRAMEBUFFER          0x8D40
#define SC_RENDERBUFFER         0x8D41
#define SC_COLOR_ATTACHMENT0    0x8CE0
#define SC_DEPTH_ATTACHMENT     0x8D00
#define SC_FRAMEBUFFER_COMPLETE 0x8CD5
#define SC_DEPTH_COMPONENT24    0x81A6
#define SC_FRAGMENT_SHADER      0x8B30
#define SC_VERTEX_SHADER        0x8B31
#define SC_COMPILE_STATUS       0x8B81
#define SC_LINK_STATUS          0x8B82
#define SC_FUNC_ADD             0x8006

typedef char GLchar_;
typedef void   (APIENTRY *PFNGenFramebuffers)(GLsizei, GLuint *);
typedef void   (APIENTRY *PFNBindFramebuffer)(GLenum, GLuint);
typedef void   (APIENTRY *PFNFramebufferTexture2D)(GLenum, GLenum, GLenum, GLuint, GLint);
typedef void   (APIENTRY *PFNBindRenderbuffer)(GLenum, GLuint);
typedef void   (APIENTRY *PFNRenderbufferStorage)(GLenum, GLenum, GLsizei, GLsizei);
typedef void   (APIENTRY *PFNFramebufferRenderbuffer)(GLenum, GLenum, GLenum, GLuint);
typedef GLenum (APIENTRY *PFNCheckFramebufferStatus)(GLenum);
typedef GLuint (APIENTRY *PFNCreateShader)(GLenum);
typedef void   (APIENTRY *PFNShaderSource)(GLuint, GLsizei, const GLchar_ *const *, const GLint *);
typedef void   (APIENTRY *PFNCompileShader)(GLuint);
typedef void   (APIENTRY *PFNGetiv)(GLuint, GLenum, GLint *);
typedef void   (APIENTRY *PFNGetInfoLog)(GLuint, GLsizei, GLsizei *, GLchar_ *);
typedef GLuint (APIENTRY *PFNCreateProgram)(void);
typedef void   (APIENTRY *PFNAttachShader)(GLuint, GLuint);
typedef void   (APIENTRY *PFNLinkProgram)(GLuint);
typedef void   (APIENTRY *PFNUseProgram)(GLuint);
typedef void   (APIENTRY *PFNDeleteObject)(GLuint);
typedef GLint  (APIENTRY *PFNGetUniformLocation)(GLuint, const GLchar_ *);
typedef void   (APIENTRY *PFNBindAttribLocation)(GLuint, GLuint, const GLchar_ *);
typedef void   (APIENTRY *PFNUniform1i)(GLint, GLint);
typedef void   (APIENTRY *PFNUniformfv)(GLint, GLsizei, const GLfloat *);
typedef void   (APIENTRY *PFNUniformiv)(GLint, GLsizei, const GLint *);
typedef void   (APIENTRY *PFNUniformMatrixfv)(GLint, GLsizei, GLboolean, const GLfloat *);
typedef void   (APIENTRY *PFNVertexAttrib4f)(GLuint, GLfloat, GLfloat, GLfloat, GLfloat);
typedef void   (APIENTRY *PFNBlendEquation)(GLenum);
typedef void   (APIENTRY *PFNBlendFuncSeparate)(GLenum, GLenum, GLenum, GLenum);
typedef void   (APIENTRY *PFNActiveTexture)(GLenum);

static struct {
    PFNGenFramebuffers gen_fb, gen_rb;
    PFNGenFramebuffers del_fb, del_rb;   /* same signature: (GLsizei, const GLuint *) */
    PFNBindFramebuffer bind_fb;
    PFNFramebufferTexture2D fb_tex;
    PFNBindRenderbuffer bind_rb;
    PFNRenderbufferStorage rb_storage;
    PFNFramebufferRenderbuffer fb_rb;
    PFNCheckFramebufferStatus check_fb;
    PFNCreateShader create_shader;
    PFNShaderSource shader_source;
    PFNCompileShader compile_shader;
    PFNGetiv get_shader_iv, get_program_iv;
    PFNGetInfoLog shader_log, program_log;
    PFNCreateProgram create_program;
    PFNAttachShader attach;
    PFNLinkProgram link;
    PFNUseProgram use;
    PFNDeleteObject del_shader, del_program;
    PFNGetUniformLocation uniform_location;
    PFNBindAttribLocation bind_attrib;
    PFNUniform1i uniform1i;
    PFNUniformfv uniformfv[4];
    PFNUniformiv uniformiv[4];
    PFNUniformMatrixfv uniform_matrix[3];
    PFNVertexAttrib4f vertex_attrib4f;
    PFNBlendEquation blend_equation;
    PFNBlendFuncSeparate blend_func_separate;
    PFNActiveTexture active_texture;
} G;

/* ------------------------------------------------------------------ OpenGlHelper.initializeTextures */
static GlCaps g_caps;
static int g_caps_ready;
static const char *g_exts;

int gl_has_extension(const char *name) {
    size_t l = strlen(name);
    for (const char *p = g_exts; p && (p = strstr(p, name)) != NULL; p += l)
        if ((p == g_exts || p[-1] == ' ') && (p[l] == ' ' || p[l] == 0)) return 1;
    return 0;
}

void *gl_proc_checked(int has_core, const char *core, int has_ext, const char *ext) {
    if (has_core) return plat_gl_proc(core);
    if (has_ext && ext) return plat_gl_proc(ext);
    return NULL;
}

const GlCaps *gl_caps(void) {
    if (g_caps_ready) return &g_caps;
    g_caps_ready = 1;
    const char *ver = (const char *)glGetString(GL_VERSION);
    g_exts = (const char *)glGetString(GL_EXTENSIONS);
    int major = ver ? atoi(ver) : 1, minor = 0;
    const char *dot = ver ? strchr(ver, '.') : NULL;
    if (dot) minor = atoi(dot + 1);
    g_caps.version = major * 10 + minor;
    int v = g_caps.version;
    g_caps.nv_fog_distance = gl_has_extension("GL_NV_fog_distance");
    g_caps.blend_square = v >= 14 || gl_has_extension("GL_NV_blend_square");
    g_caps.multitexture = v >= 13 || gl_has_extension("GL_ARB_multitexture");
    g_caps.multi_draw = v >= 14 || gl_has_extension("GL_EXT_multi_draw_arrays");
    g_caps.vbo = v >= 15 || gl_has_extension("GL_ARB_vertex_buffer_object");
    g_caps.vbo_arb = v < 15 && g_caps.vbo;
    g_caps.copy_buffer = v >= 31 || gl_has_extension("GL_ARB_copy_buffer");
    g_caps.glsl120 = v >= 21;
    g_caps.blend_equation = v >= 14 || gl_has_extension("GL_EXT_blend_minmax");
    g_caps.blend_func_separate = v >= 14 || gl_has_extension("GL_EXT_blend_func_separate");
    g_caps.blend_color = v >= 14 || gl_has_extension("GL_EXT_blend_color");
    g_caps.blit_framebuffer = v >= 30 || gl_has_extension("GL_ARB_framebuffer_object") || gl_has_extension("GL_EXT_framebuffer_blit");
    g_caps.timer_query = v >= 33 || gl_has_extension("GL_ARB_timer_query");

    G.active_texture = (PFNActiveTexture)(uintptr_t)gl_proc_checked(v >= 13, "glActiveTexture", g_caps.multitexture, "glActiveTextureARB");
    G.blend_equation = (PFNBlendEquation)(uintptr_t)gl_proc_checked(v >= 14, "glBlendEquation", g_caps.blend_equation, "glBlendEquationEXT");
    G.blend_func_separate = (PFNBlendFuncSeparate)(uintptr_t)gl_proc_checked(v >= 14, "glBlendFuncSeparate", g_caps.blend_func_separate,
                                                                  "glBlendFuncSeparateEXT");

    /* framebufferSupported: OpenGL 1.4 (or EXT_blend_func_separate) and one of the three framebuffer flavours */
    int gl14 = v >= 14 || gl_has_extension("GL_EXT_blend_func_separate");
    int core_fb = v >= 30 || gl_has_extension("GL_ARB_framebuffer_object");
    int ext_fb = gl_has_extension("GL_EXT_framebuffer_object");
    if (gl14 && (core_fb || ext_fb)) {
        const char *s = core_fb ? "" : "EXT";
        char n[64];
#define FBPROC(field, type, name) do { snprintf(n, sizeof n, "%s%s", name, s); G.field = (type)(uintptr_t)plat_gl_proc(n); } while (0)
        FBPROC(gen_fb, PFNGenFramebuffers, "glGenFramebuffers");
        FBPROC(del_fb, PFNGenFramebuffers, "glDeleteFramebuffers");
        FBPROC(bind_fb, PFNBindFramebuffer, "glBindFramebuffer");
        FBPROC(fb_tex, PFNFramebufferTexture2D, "glFramebufferTexture2D");
        FBPROC(gen_rb, PFNGenFramebuffers, "glGenRenderbuffers");
        FBPROC(del_rb, PFNGenFramebuffers, "glDeleteRenderbuffers");
        FBPROC(bind_rb, PFNBindRenderbuffer, "glBindRenderbuffer");
        FBPROC(rb_storage, PFNRenderbufferStorage, "glRenderbufferStorage");
        FBPROC(fb_rb, PFNFramebufferRenderbuffer, "glFramebufferRenderbuffer");
        FBPROC(check_fb, PFNCheckFramebufferStatus, "glCheckFramebufferStatus");
#undef FBPROC
        g_caps.framebuffer = G.gen_fb && G.del_fb && G.bind_fb && G.fb_tex && G.gen_rb && G.del_rb && G.bind_rb &&
                             G.rb_storage && G.fb_rb && G.check_fb;
    }
    /* shadersAvailable: OpenGL 2.1, or ARB_shader_objects + ARB_vertex_shader + ARB_fragment_shader */
    int core_sh = v >= 21, arb_sh = gl_has_extension("GL_ARB_shader_objects") && gl_has_extension("GL_ARB_vertex_shader") &&
                                     gl_has_extension("GL_ARB_fragment_shader");
    if (core_sh || arb_sh) {
        int a = !core_sh;
        G.create_shader = (PFNCreateShader)(uintptr_t)plat_gl_proc(a ? "glCreateShaderObjectARB" : "glCreateShader");
        G.shader_source = (PFNShaderSource)(uintptr_t)plat_gl_proc(a ? "glShaderSourceARB" : "glShaderSource");
        G.compile_shader = (PFNCompileShader)(uintptr_t)plat_gl_proc(a ? "glCompileShaderARB" : "glCompileShader");
        G.get_shader_iv = (PFNGetiv)(uintptr_t)plat_gl_proc(a ? "glGetObjectParameterivARB" : "glGetShaderiv");
        G.get_program_iv = (PFNGetiv)(uintptr_t)plat_gl_proc(a ? "glGetObjectParameterivARB" : "glGetProgramiv");
        G.shader_log = (PFNGetInfoLog)(uintptr_t)plat_gl_proc(a ? "glGetInfoLogARB" : "glGetShaderInfoLog");
        G.program_log = (PFNGetInfoLog)(uintptr_t)plat_gl_proc(a ? "glGetInfoLogARB" : "glGetProgramInfoLog");
        G.create_program = (PFNCreateProgram)(uintptr_t)plat_gl_proc(a ? "glCreateProgramObjectARB" : "glCreateProgram");
        G.attach = (PFNAttachShader)(uintptr_t)plat_gl_proc(a ? "glAttachObjectARB" : "glAttachShader");
        G.link = (PFNLinkProgram)(uintptr_t)plat_gl_proc(a ? "glLinkProgramARB" : "glLinkProgram");
        G.use = (PFNUseProgram)(uintptr_t)plat_gl_proc(a ? "glUseProgramObjectARB" : "glUseProgram");
        G.del_shader = (PFNDeleteObject)(uintptr_t)plat_gl_proc(a ? "glDeleteObjectARB" : "glDeleteShader");
        G.del_program = (PFNDeleteObject)(uintptr_t)plat_gl_proc(a ? "glDeleteObjectARB" : "glDeleteProgram");
        G.uniform_location = (PFNGetUniformLocation)(uintptr_t)plat_gl_proc(a ? "glGetUniformLocationARB" : "glGetUniformLocation");
        G.bind_attrib = (PFNBindAttribLocation)(uintptr_t)plat_gl_proc(a ? "glBindAttribLocationARB" : "glBindAttribLocation");
        G.uniform1i = (PFNUniform1i)(uintptr_t)plat_gl_proc(a ? "glUniform1iARB" : "glUniform1i");
        static const char *const FV[4] = {"glUniform1fv", "glUniform2fv", "glUniform3fv", "glUniform4fv"};
        static const char *const IV[4] = {"glUniform1iv", "glUniform2iv", "glUniform3iv", "glUniform4iv"};
        static const char *const MV[3] = {"glUniformMatrix2fv", "glUniformMatrix3fv", "glUniformMatrix4fv"};
        char n[64];
        int ok = 1;
        for (int i = 0; i < 4; i++) {
            snprintf(n, sizeof n, "%s%s", FV[i], a ? "ARB" : "");
            G.uniformfv[i] = (PFNUniformfv)(uintptr_t)plat_gl_proc(n);
            snprintf(n, sizeof n, "%s%s", IV[i], a ? "ARB" : "");
            G.uniformiv[i] = (PFNUniformiv)(uintptr_t)plat_gl_proc(n);
            ok = ok && G.uniformfv[i] && G.uniformiv[i];
        }
        for (int i = 0; i < 3; i++) {
            snprintf(n, sizeof n, "%s%s", MV[i], a ? "ARB" : "");
            G.uniform_matrix[i] = (PFNUniformMatrixfv)(uintptr_t)plat_gl_proc(n);
            ok = ok && G.uniform_matrix[i];
        }
        G.vertex_attrib4f = (PFNVertexAttrib4f)(uintptr_t)plat_gl_proc(a ? "glVertexAttrib4fARB" : "glVertexAttrib4f");
        g_caps.shaders = g_caps.framebuffer && ok && G.create_shader && G.shader_source && G.compile_shader &&
                         G.get_shader_iv && G.get_program_iv && G.shader_log && G.program_log && G.create_program &&
                         G.attach && G.link && G.use && G.del_shader && G.del_program && G.uniform_location &&
                         G.bind_attrib && G.uniform1i && G.vertex_attrib4f && G.active_texture;
    }
    log_info("render: OpenGL %d.%d, framebuffers %s, shaders %s, NV_fog_distance %s", v / 10, v % 10,
             g_caps.framebuffer ? "yes" : "no", g_caps.shaders ? "yes" : "no", g_caps.nv_fog_distance ? "yes" : "no");
    return &g_caps;
}

int sg_supported(void) {
    /* read once: called a few times a frame, and the C library's getenv takes 4-5 microseconds here */
    static int no_shaders = -1;
    if (no_shaders < 0) no_shaders = getenv("SC_NO_SHADERS") != NULL;
    if (no_shaders) return 0;
    return gl_caps()->shaders && g_options.fbo_enable;
}

void gl_blend_func_separate(int src_rgb, int dst_rgb, int src_a, int dst_a) {
    gl_caps();
    if (G.blend_func_separate) G.blend_func_separate((GLenum)src_rgb, (GLenum)dst_rgb, (GLenum)src_a, (GLenum)dst_a);
    else glBlendFunc((GLenum)src_rgb, (GLenum)dst_rgb);
}

/* ------------------------------------------------------------------ the group */
typedef struct SgTarget {
    char name[64];
    int w, h, follows_main;      /* follows_main: in listFramebuffers, so createBindFramebuffers resizes it */
    GLuint fbo, tex, depth;
} SgTarget;

enum { U_INT1, U_INT2, U_INT3, U_INT4, U_FLOAT1, U_FLOAT2, U_FLOAT3, U_FLOAT4, U_MAT2, U_MAT3, U_MAT4 };
typedef struct SgUniform { char name[48]; int type, count; float v[16]; GLint loc; } SgUniform;

/* JsonBlendingMode */
typedef struct SgBlend { int separate, opaque, src_rgb, dst_rgb, src_a, dst_a, func; } SgBlend;

typedef struct SgSampler { char name[48]; int has_file; GLint loc; } SgSampler;
typedef struct SgAux { char name[48]; int target; GLuint tex; int w, h; } SgAux;   /* target >= 0, or a texture */

typedef struct SgPass {
    GLuint prog, vs, fs;
    int in, out;
    SgUniform u[24];
    int nu;
    SgSampler s[8];
    int ns;
    SgAux aux[8];
    int naux;
    SgBlend blend;
    int cull;
} SgPass;

struct ShaderGroup {
    char name[96];
    SgTarget t[16];
    int nt;
    SgPass p[24];
    int np;
    int main_w, main_h;
    float proj[16];                  /* row-major, uploaded transposed like ShaderUniform.set(Matrix4f) */
    float time, last_stamp;
};

/* the window's framebuffer read as a texture */
static GLuint g_main_tex;
static int g_main_tex_w, g_main_tex_h, g_main_valid;

static char *load_text(const char *path) {
    size_t len = 0;
    /* a ResourceLocation's "namespace:path" (a mod's group: EntityRenderer.loadShader), else minecraft's [fgmisc] */
    char ns[64] = "minecraft";
    const char *colon = strchr(path, ':');
    if (colon && (size_t)(colon - path) < sizeof ns) {
        memcpy(ns, path, (size_t)(colon - path));
        ns[colon - path] = 0;
        path = colon + 1;
    }
    uint8_t *d = assets_load(ns, path, &len);
    if (!d) return NULL;
    char *s = xmalloc(len + 1);
    memcpy(s, d, len);
    s[len] = 0;
    free(d);
    return s;
}

/* Framebuffer.setFramebufferFilter(GL_NEAREST): nearest, GL_CLAMP */
static void tex_params_nearest_clamp(void) {
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, SC_CLAMP);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, SC_CLAMP);
}

static void target_delete(SgTarget *t) {
    if (t->depth) G.del_rb(1, &t->depth);
    if (t->tex) glDeleteTextures(1, &t->tex);
    if (t->fbo) G.del_fb(1, &t->fbo);
    t->fbo = t->tex = t->depth = 0;
}

/* Framebuffer.framebufferClear: the group's targets clear to (0, 0, 0, 0), the main framebuffer to its default
 * (1, 1, 1, 0); both with depth */
void sg_target_clear(ShaderGroup *g, int t) {
    sg_target_bind(g, t, 1);
    if (t == SG_MAIN) glClearColor(1.0f, 1.0f, 1.0f, 0.0f);
    else glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClearDepth(1.0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    G.bind_fb(SC_FRAMEBUFFER, 0);
    if (t == SG_MAIN) g_main_valid = 0;
}

/* Framebuffer.createBindFramebuffer: an RGBA8 texture and a 24-bit depth renderbuffer, then a clear */
static int target_create(ShaderGroup *g, SgTarget *t, int w, int h) {
    target_delete(t);
    t->w = w; t->h = h;
    G.gen_fb(1, &t->fbo);
    glGenTextures(1, &t->tex);
    G.gen_rb(1, &t->depth);
    glBindTexture(GL_TEXTURE_2D, t->tex);
    tex_params_nearest_clamp();
    glTexImage2D(GL_TEXTURE_2D, 0, SC_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    G.bind_fb(SC_FRAMEBUFFER, t->fbo);
    G.fb_tex(SC_FRAMEBUFFER, SC_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t->tex, 0);
    G.bind_rb(SC_RENDERBUFFER, t->depth);
    G.rb_storage(SC_RENDERBUFFER, SC_DEPTH_COMPONENT24, w, h);
    G.fb_rb(SC_FRAMEBUFFER, SC_DEPTH_ATTACHMENT, SC_RENDERBUFFER, t->depth);
    GLenum st = G.check_fb(SC_FRAMEBUFFER);
    G.bind_fb(SC_FRAMEBUFFER, 0);
    glBindTexture(GL_TEXTURE_2D, 0);
    if (st != SC_FRAMEBUFFER_COMPLETE) {
        log_warn("shader: framebuffer %s is incomplete (0x%x)", t->name, (unsigned)st);
        return 0;
    }
    sg_target_clear(g, (int)(t - g->t));
    return 1;
}

static void reset_projection(ShaderGroup *g) {
    memset(g->proj, 0, sizeof g->proj);
    g->proj[0] = 2.0f / (float)g->main_w;            /* m00 */
    g->proj[5] = 2.0f / (float)(-g->main_h);         /* m11 */
    g->proj[10] = -0.0020001999f;                    /* m22 */
    g->proj[15] = 1.0f;                              /* m33 */
    g->proj[3] = -1.0f;                              /* m03 */
    g->proj[7] = 1.0f;                               /* m13 */
    g->proj[11] = -1.0001999f;                       /* m23 */
}

int sg_target(ShaderGroup *g, const char *name) {
    if (!g || !name) return -1;
    if (!strcmp(name, "minecraft:main")) return SG_MAIN;
    for (int i = 0; i < g->nt; i++) if (!strcmp(g->t[i].name, name)) return i;
    return -1;
}

void sg_target_bind(ShaderGroup *g, int t, int viewport) {
    if (t == SG_MAIN || !g || t < 0 || t >= g->nt) {
        G.bind_fb(SC_FRAMEBUFFER, 0);
        if (viewport && g) glViewport(0, 0, g->main_w, g->main_h);
        return;
    }
    G.bind_fb(SC_FRAMEBUFFER, g->t[t].fbo);
    if (viewport) glViewport(0, 0, g->t[t].w, g->t[t].h);
}

/* the texture behind a target; for the main framebuffer a fresh copy of what has been drawn so far */
static GLuint target_texture(ShaderGroup *g, int t, int *w, int *h) {
    if (t != SG_MAIN) { *w = g->t[t].w; *h = g->t[t].h; return g->t[t].tex; }
    *w = g->main_w; *h = g->main_h;
    if (!g_main_tex || g_main_tex_w != g->main_w || g_main_tex_h != g->main_h) {
        if (!g_main_tex) glGenTextures(1, &g_main_tex);
        glBindTexture(GL_TEXTURE_2D, g_main_tex);
        tex_params_nearest_clamp();
        glTexImage2D(GL_TEXTURE_2D, 0, SC_RGBA8, g->main_w, g->main_h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        g_main_tex_w = g->main_w; g_main_tex_h = g->main_h;
        g_main_valid = 0;
    }
    if (!g_main_valid) {
        G.bind_fb(SC_FRAMEBUFFER, 0);
        glBindTexture(GL_TEXTURE_2D, g_main_tex);
        glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, g->main_w, g->main_h);
        g_main_valid = 1;
    }
    return g_main_tex;
}

/* ShaderUniform.parseType */
static int uniform_type(const char *s) {
    if (!strcmp(s, "int")) return U_INT1;
    if (!strcmp(s, "float")) return U_FLOAT1;
    if (!strncmp(s, "matrix", 6)) {
        if (!strcmp(s + 6, "2x2")) return U_MAT2;
        if (!strcmp(s + 6, "3x3")) return U_MAT3;
        if (!strcmp(s + 6, "4x4")) return U_MAT4;
    }
    return -1;
}

/* JsonBlendingMode.stringToBlendFactor / stringToBlendFunction */
static int blend_factor(const char *str) {
    char s[48];
    int n = 0;
    for (const char *p = str; *p && n < 40; p++) {
        if (*p == ' ' || *p == '\t' || *p == '_') continue;
        s[n++] = (char)(*p >= 'A' && *p <= 'Z' ? *p + 32 : *p);
    }
    s[n] = 0;
    /* replaceAll("one", "1"), ("zero", "0"), ("minus", "-") */
    char t[48];
    int m = 0;
    for (int i = 0; s[i] && m < 46;) {
        if (!strncmp(s + i, "one", 3)) { t[m++] = '1'; i += 3; }
        else if (!strncmp(s + i, "zero", 4)) { t[m++] = '0'; i += 4; }
        else if (!strncmp(s + i, "minus", 5)) { t[m++] = '-'; i += 5; }
        else t[m++] = s[i++];
    }
    t[m] = 0;
    static const struct { const char *n; int v; } F[] = {
        {"0", 0}, {"1", 1}, {"srccolor", 768}, {"1-srccolor", 769}, {"dstcolor", 774}, {"1-dstcolor", 775},
        {"srcalpha", 770}, {"1-srcalpha", 771}, {"dstalpha", 772}, {"1-dstalpha", 773}};
    for (size_t i = 0; i < sizeof F / sizeof F[0]; i++) if (!strcmp(t, F[i].n)) return F[i].v;
    return -1;
}

static int blend_function(const char *str) {
    char s[32];
    int n = 0;
    for (const char *p = str; *p && n < 30; p++) {
        if (*p == ' ' || *p == '\t') continue;
        s[n++] = (char)(*p >= 'A' && *p <= 'Z' ? *p + 32 : *p);
    }
    s[n] = 0;
    if (!strcmp(s, "subtract")) return 32778;
    if (!strcmp(s, "reversesubtract") || !strcmp(s, "reverse_subtract")) return 32779;
    if (!strcmp(s, "min")) return 32775;
    if (!strcmp(s, "max")) return 32776;
    return SC_FUNC_ADD;
}

/* JsonBlendingMode.parseBlendNode */
static SgBlend parse_blend(const JVal *b) {
    SgBlend m = {0, 1, 1, 0, 1, 0, SC_FUNC_ADD};
    if (!b || b->type != J_OBJ) return m;
    int func = SC_FUNC_ADD, src = 1, dst = 0, srca = 1, dsta = 0, opaque = 1, sep = 0;
    const JVal *v;
    if ((v = json_get(b, "func")) && v->type == J_STR && (func = blend_function(v->str)) != SC_FUNC_ADD) opaque = 0;
    if ((v = json_get(b, "srcrgb")) && v->type == J_STR && (src = blend_factor(v->str)) != 1) opaque = 0;
    if ((v = json_get(b, "dstrgb")) && v->type == J_STR && (dst = blend_factor(v->str)) != 0) opaque = 0;
    if ((v = json_get(b, "srcalpha")) && v->type == J_STR) { srca = blend_factor(v->str); if (srca != 1) opaque = 0; sep = 1; }
    if ((v = json_get(b, "dstalpha")) && v->type == J_STR) { dsta = blend_factor(v->str); if (dsta != 0) opaque = 0; sep = 1; }
    if (opaque) return m;
    m.opaque = 0;
    m.func = func;
    m.src_rgb = src; m.dst_rgb = dst;
    m.separate = sep;
    m.src_a = sep ? srca : src;
    m.dst_a = sep ? dsta : dst;
    return m;
}

/* JsonBlendingMode.apply and its static lastApplied, quirks included: the GL state is only touched when the mode
 * differs from the last one applied, and lastApplied itself only moves when the opacity changes */
static SgBlend g_last_blend;
static int g_last_blend_set;

static void blend_apply(const SgBlend *m) {
    if (g_last_blend_set && !memcmp(m, &g_last_blend, sizeof *m)) return;
    if (!g_last_blend_set || m->opaque != g_last_blend.opaque) {
        g_last_blend = *m;
        g_last_blend_set = 1;
        if (m->opaque) { glDisable(GL_BLEND); return; }
        glEnable(GL_BLEND);
    }
    if (G.blend_equation) G.blend_equation((GLenum)m->func);
    if (m->separate) gl_blend_func_separate(m->src_rgb, m->dst_rgb, m->src_a, m->dst_a);
    else glBlendFunc((GLenum)m->src_rgb, (GLenum)m->dst_rgb);
}

/* ShaderLoader.loadShader: shaders/program/<name>.vsh / .fsh */
static GLuint compile(const char *name, int fragment) {
    char path[160];
    snprintf(path, sizeof path, "shaders/program/%s.%s", name, fragment ? "fsh" : "vsh");
    char *src = load_text(path);
    if (!src) { log_warn("shader: no %s", path); return 0; }
    GLuint sh = G.create_shader(fragment ? SC_FRAGMENT_SHADER : SC_VERTEX_SHADER);
    const GLchar_ *srcs[1] = {src};
    G.shader_source(sh, 1, srcs, NULL);
    G.compile_shader(sh);
    free(src);
    GLint ok = 0;
    G.get_shader_iv(sh, SC_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024];
        GLsizei n = 0;
        G.shader_log(sh, (GLsizei)sizeof log - 1, &n, log);
        log[n > 0 && n < (GLsizei)sizeof log ? n : 0] = 0;
        log_warn("shader: couldn't compile %s program %s: %s", fragment ? "fragment" : "vertex", name, log);
        G.del_shader(sh);
        return 0;
    }
    return sh;
}

static SgUniform *pass_uniform(SgPass *p, const char *name) {
    for (int i = 0; i < p->nu; i++) if (p->u[i].loc != -1 && !strcmp(p->u[i].name, name)) return &p->u[i];
    return NULL;   /* getShaderUniformOrDefault: a uniform the program lacks is ShaderDefault, which ignores writes */
}

/* new ShaderManager(resourceManager, name): shaders/program/<name>.json */
static int load_program(SgPass *p, const char *name) {
    char path[160];
    snprintf(path, sizeof path, "shaders/program/%s.json", name);
    char *text = load_text(path);
    if (!text) { log_warn("shader: no %s", path); return 0; }
    JVal *j = json_parse(text);
    free(text);
    if (!j || j->type != J_OBJ) { json_free(j); log_warn("shader: bad %s", path); return 0; }
    const char *vname = json_str(j, "vertex", ""), *fname = json_str(j, "fragment", "");
    const JVal *samplers = json_get(j, "samplers");
    for (int i = 0; samplers && samplers->type == J_ARR && i < samplers->count && p->ns < 8; i++) {
        const JVal *s = samplers->items[i];
        snprintf(p->s[p->ns].name, sizeof p->s[0].name, "%s", json_str(s, "name", ""));
        const JVal *f = json_get(s, "file");
        p->s[p->ns].has_file = f && f->type == J_STR;
        p->ns++;
    }
    const JVal *uniforms = json_get(j, "uniforms");
    for (int i = 0; uniforms && uniforms->type == J_ARR && i < uniforms->count && p->nu < 24; i++) {
        const JVal *u = uniforms->items[i];
        SgUniform *su = &p->u[p->nu];
        memset(su, 0, sizeof *su);
        snprintf(su->name, sizeof su->name, "%s", json_str(u, "name", ""));
        int type = uniform_type(json_str(u, "type", ""));
        int count = (int)json_num(u, "count", 1);
        const JVal *vals = json_get(u, "values");
        int nv = vals && vals->type == J_ARR ? vals->count : 0;
        if (nv != count && nv > 1) { log_warn("shader: %s: invalid amount of values for %s", path, su->name); json_free(j); return 0; }
        float f[16] = {0};
        for (int k = 0; k < nv && k < 16; k++) f[k] = vals->items[k]->type == J_NUM ? (float)vals->items[k]->num : 0.0f;
        if (count > 1 && nv == 1) for (int k = 1; k < count && k < 16; k++) f[k] = f[0];
        int extra = count > 1 && count <= 4 && type < U_MAT2 ? count - 1 : 0;
        su->type = type + extra;
        su->count = count;
        if (su->type <= U_INT4) for (int k = 0; k < 4; k++) su->v[k] = (float)(int)f[k];
        else memcpy(su->v, f, sizeof su->v);
        p->nu++;
    }
    p->blend = parse_blend(json_get(j, "blend"));
    p->cull = json_bool(j, "cull", 1);
    p->vs = compile(vname, 0);
    p->fs = p->vs ? compile(fname, 1) : 0;
    json_free(j);
    if (!p->vs || !p->fs) return 0;
    /* ShaderLinkHelper.linkProgram. Position is the quad's only attribute; vanilla relies on the driver giving it
     * location 0, which is bound explicitly here since the quad is drawn through generic attribute 0. */
    p->prog = G.create_program();
    G.attach(p->prog, p->vs);
    G.attach(p->prog, p->fs);
    G.bind_attrib(p->prog, 0, "Position");
    G.link(p->prog);
    GLint ok = 0;
    G.get_program_iv(p->prog, SC_LINK_STATUS, &ok);
    if (!ok) {
        char log[1024];
        GLsizei n = 0;
        G.program_log(p->prog, (GLsizei)sizeof log - 1, &n, log);
        log[n > 0 && n < (GLsizei)sizeof log ? n : 0] = 0;
        log_warn("shader: error encountered when linking program %s: %s", name, log);
        return 0;
    }
    /* ShaderManager.setupUniforms: samplers and uniforms the program does not have are dropped */
    for (int i = 0; i < p->ns; i++) p->s[i].loc = G.uniform_location(p->prog, p->s[i].name);
    int k = 0;
    for (int i = 0; i < p->ns; i++) {
        if (p->s[i].loc == -1) { log_warn("shader %s could not find sampler named %s", name, p->s[i].name); continue; }
        p->s[k++] = p->s[i];
    }
    p->ns = k;
    for (int i = 0; i < p->nu; i++) {
        p->u[i].loc = G.uniform_location(p->prog, p->u[i].name);
        if (p->u[i].loc == -1) log_warn("shader %s: could not find uniform named %s", name, p->u[i].name);
    }
    return 1;
}

static void pass_free(SgPass *p) {
    if (p->prog) G.del_program(p->prog);
    if (p->vs) G.del_shader(p->vs);
    if (p->fs) G.del_shader(p->fs);
    p->prog = p->vs = p->fs = 0;
}

void sg_free(ShaderGroup *g) {
    if (!g) return;
    for (int i = 0; i < g->nt; i++) target_delete(&g->t[i]);
    for (int i = 0; i < g->np; i++) pass_free(&g->p[i]);
    free(g);
}

/* ShaderGroup.initTarget / addFramebuffer */
static int add_target(ShaderGroup *g, const char *name, int w, int h) {
    if (g->nt >= 16) return 0;
    if (sg_target(g, name) >= 0) { log_warn("shader: %s is already defined", name); return 0; }
    SgTarget *t = &g->t[g->nt++];
    memset(t, 0, sizeof *t);
    snprintf(t->name, sizeof t->name, "%s", name);
    t->follows_main = w == g->main_w && h == g->main_h;
    return target_create(g, t, w, h);
}

/* ShaderGroup.parsePass */
static int parse_pass(ShaderGroup *g, const JVal *pj) {
    if (g->np >= 24) return 0;
    SgPass *p = &g->p[g->np];
    memset(p, 0, sizeof *p);
    const char *name = json_str(pj, "name", ""), *in = json_str(pj, "intarget", ""), *out = json_str(pj, "outtarget", "");
    p->in = sg_target(g, in);
    p->out = sg_target(g, out);
    if (p->in == -1) { log_warn("shader: input target '%s' does not exist", in); return 0; }
    if (p->out == -1) { log_warn("shader: output target '%s' does not exist", out); return 0; }
    g->np++;                                     /* counted now so sg_free releases a half-made pass */
    if (!load_program(p, name)) return 0;
    const JVal *aux = json_get(pj, "auxtargets");
    for (int i = 0; aux && aux->type == J_ARR && i < aux->count && p->naux < 8; i++) {
        const JVal *a = aux->items[i];
        SgAux *x = &p->aux[p->naux];
        snprintf(x->name, sizeof x->name, "%s", json_str(a, "name", ""));
        const char *id = json_str(a, "id", "");
        x->target = sg_target(g, id);
        if (x->target >= 0 || x->target == SG_MAIN) {
            int w, h;
            if (x->target == SG_MAIN) { w = g->main_w; h = g->main_h; }
            else { w = g->t[x->target].w; h = g->t[x->target].h; }
            x->w = w; x->h = h;
        } else {
            /* a texture: textures/effect/<id>.png, filtered as "bilinear" asks */
            char path[128];
            snprintf(path, sizeof path, "textures/effect/%s.png", id);
            const Texture *t = tex_get(path);
            glBindTexture(GL_TEXTURE_2D, t->id);
            int bl = json_bool(a, "bilinear", 0);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, bl ? GL_LINEAR : GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, bl ? GL_LINEAR : GL_NEAREST);
            x->target = -1;
            x->tex = t->id;
            x->w = (int)json_num(a, "width", 0);
            x->h = (int)json_num(a, "height", 0);
        }
        p->naux++;
    }
    /* ShaderGroup.initUniform: a pass's own values for its program's uniforms */
    const JVal *uni = json_get(pj, "uniforms");
    for (int i = 0; uni && uni->type == J_ARR && i < uni->count; i++) {
        const JVal *u = uni->items[i];
        const char *un = json_str(u, "name", "");
        SgUniform *su = NULL;
        for (int k = 0; k < p->nu; k++) if (p->u[k].loc != -1 && !strcmp(p->u[k].name, un)) su = &p->u[k];
        if (!su) { log_warn("shader: uniform '%s' does not exist", un); return 0; }
        const JVal *vals = json_get(u, "values");
        for (int k = 0; vals && vals->type == J_ARR && k < vals->count && k < 4; k++)
            su->v[k] = vals->items[k]->type == J_NUM ? (float)vals->items[k]->num : 0.0f;
    }
    return 1;
}

ShaderGroup *sg_load(const char *path, int width, int height) {
    if (!sg_supported() || width <= 0 || height <= 0) return NULL;
    char *text = load_text(path);
    if (!text) { log_warn("Failed to load shader: %s", path); return NULL; }
    JVal *j = json_parse(text);
    free(text);
    if (!j || j->type != J_OBJ) { json_free(j); log_warn("Failed to load shader: %s", path); return NULL; }
    ShaderGroup *g = xcalloc(1, sizeof *g);
    snprintf(g->name, sizeof g->name, strchr(path, ':') ? "%s" : "minecraft:%s", path);
    g->main_w = width;
    g->main_h = height;
    reset_projection(g);
    int ok = 1;
    const JVal *targets = json_get(j, "targets");
    for (int i = 0; ok && targets && targets->type == J_ARR && i < targets->count; i++) {
        const JVal *t = targets->items[i];
        if (t->type == J_STR) ok = add_target(g, t->str, g->main_w, g->main_h);
        else ok = add_target(g, json_str(t, "name", ""), (int)json_num(t, "width", g->main_w), (int)json_num(t, "height", g->main_h));
    }
    const JVal *passes = json_get(j, "passes");
    for (int i = 0; ok && passes && passes->type == J_ARR && i < passes->count; i++) ok = parse_pass(g, passes->items[i]);
    json_free(j);
    G.use(0);
    glBindTexture(GL_TEXTURE_2D, 0);
    if (!ok) { log_warn("Failed to load shader: %s", path); sg_free(g); return NULL; }
    return g;
}

/* ShaderGroup.createBindFramebuffers */
void sg_resize(ShaderGroup *g, int width, int height) {
    if (!g || width <= 0 || height <= 0 || (width == g->main_w && height == g->main_h)) return;
    g->main_w = width;
    g->main_h = height;
    reset_projection(g);
    for (int i = 0; i < g->nt; i++) if (g->t[i].follows_main) target_create(g, &g->t[i], width, height);
}

static void upload(const SgUniform *u) {
    if (u->loc == -1) return;
    if (u->type <= U_INT4) {
        GLint iv[4] = {(GLint)u->v[0], (GLint)u->v[1], (GLint)u->v[2], (GLint)u->v[3]};
        G.uniformiv[u->type - U_INT1](u->loc, 1, iv);
    } else if (u->type <= U_FLOAT4) {
        G.uniformfv[u->type - U_FLOAT1](u->loc, 1, u->v);
    } else {
        G.uniform_matrix[u->type - U_MAT2](u->loc, 1, GL_TRUE, u->v);   /* ShaderUniform.uploadFloatMatrix: transposed */
    }
}

static void set2(SgPass *p, const char *name, float a, float b) {
    SgUniform *u = pass_uniform(p, name);
    if (u) { u->v[0] = a; u->v[1] = b; }
}

/* Shader.render */
static void pass_render(ShaderGroup *g, SgPass *p, float time) {
    /* preRender */
    glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_ALPHA_TEST);
    glDisable(GL_FOG);
    glDisable(GL_LIGHTING);
    glDisable(GL_COLOR_MATERIAL);
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, 0);
    int in_w, in_h;
    GLuint in_tex = target_texture(g, p->in, &in_w, &in_h);
    int out_w = p->out == SG_MAIN ? g->main_w : g->t[p->out].w, out_h = p->out == SG_MAIN ? g->main_h : g->t[p->out].h;
    glViewport(0, 0, out_w, out_h);
    /* the sampler textures, by sampler name: DiffuseSampler is the input, then the auxiliary targets */
    GLuint tex[8] = {0};
    int has[8] = {0};
    for (int i = 0; i < p->ns; i++) {
        if (!strcmp(p->s[i].name, "DiffuseSampler")) { tex[i] = in_tex; has[i] = 1; }
        for (int k = 0; k < p->naux; k++) {
            if (strcmp(p->s[i].name, p->aux[k].name)) continue;
            int w, h;
            tex[i] = p->aux[k].target == -1 ? p->aux[k].tex : target_texture(g, p->aux[k].target, &w, &h);
            has[i] = 1;
        }
    }
    for (int k = 0; k < p->naux; k++) {
        char n[16];
        snprintf(n, sizeof n, "AuxSize%d", k);
        set2(p, n, (float)p->aux[k].w, (float)p->aux[k].h);
    }
    SgUniform *pm = pass_uniform(p, "ProjMat");
    if (pm) memcpy(pm->v, g->proj, sizeof g->proj);
    set2(p, "InSize", (float)in_w, (float)in_h);
    set2(p, "OutSize", (float)out_w, (float)out_h);
    SgUniform *tu = pass_uniform(p, "Time");
    if (tu) tu->v[0] = time;
    set2(p, "ScreenSize", (float)g->main_w, (float)g->main_h);
    /* ShaderManager.useShader */
    blend_apply(&p->blend);
    G.use(p->prog);
    if (p->cull) glEnable(GL_CULL_FACE); else glDisable(GL_CULL_FACE);
    for (int i = 0; i < p->ns; i++) {
        if (!has[i]) continue;
        G.active_texture((GLenum)(SC_TEXTURE0 + i));
        glEnable(GL_TEXTURE_2D);
        glBindTexture(GL_TEXTURE_2D, tex[i]);
        G.uniform1i(p->s[i].loc, i);
    }
    for (int i = 0; i < p->nu; i++) upload(&p->u[i]);
    sg_target_clear(g, p->out);
    sg_target_bind(g, p->out, 0);
    glDepthMask(GL_FALSE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    float w = (float)out_w, h = (float)out_h;
    glBegin(GL_QUADS);
    G.vertex_attrib4f(0, 0.0f, h, 500.0f, 1.0f);
    G.vertex_attrib4f(0, w, h, 500.0f, 1.0f);
    G.vertex_attrib4f(0, w, 0.0f, 500.0f, 1.0f);
    G.vertex_attrib4f(0, 0.0f, 0.0f, 500.0f, 1.0f);
    glEnd();
    glDepthMask(GL_TRUE);
    /* ShaderManager.endShader */
    G.use(0);
    for (int i = 0; i < p->ns; i++) {
        if (!has[i]) continue;
        G.active_texture((GLenum)(SC_TEXTURE0 + i));
        glBindTexture(GL_TEXTURE_2D, 0);
    }
    G.bind_fb(SC_FRAMEBUFFER, 0);
    if (p->out == SG_MAIN) g_main_valid = 0;
}

void sg_render(ShaderGroup *g, float partial) {
    if (!g) return;
    if (partial < g->last_stamp) {
        g->time += 1.0f - g->last_stamp;
        g->time += partial;
    } else {
        g->time += partial - g->last_stamp;
    }
    g->last_stamp = partial;
    while (g->time > 20.0f) g->time -= 20.0f;
    g_main_valid = 0;                            /* the window has been drawn into since the last group ran */
    for (int i = 0; i < g->np; i++) pass_render(g, &g->p[i], g->time / 20.0f);
    G.active_texture(SC_TEXTURE0);
    glEnable(GL_TEXTURE_2D);
}

/* Framebuffer.framebufferRenderExt(width, height, false): the target's texture over the whole window, with whatever
 * blending the caller set up */
void sg_target_draw(ShaderGroup *g, int t, int width, int height) {
    if (!g || t < 0 || t >= g->nt) return;
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0.0, (double)width, (double)height, 0.0, 1000.0, 3000.0);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glTranslatef(0.0f, 0.0f, -2000.0f);
    glViewport(0, 0, width, height);
    glEnable(GL_TEXTURE_2D);
    glDisable(GL_LIGHTING);
    glDisable(GL_ALPHA_TEST);
    glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
    glBindTexture(GL_TEXTURE_2D, g->t[t].tex);
    float f = (float)width, f2 = (float)height;
    glBegin(GL_QUADS);
    glTexCoord2f(0.0f, 0.0f); glVertex3f(0.0f, f2, 0.0f);
    glTexCoord2f(1.0f, 0.0f); glVertex3f(f, f2, 0.0f);
    glTexCoord2f(1.0f, 1.0f); glVertex3f(f, 0.0f, 0.0f);
    glTexCoord2f(0.0f, 1.0f); glVertex3f(0.0f, 0.0f, 0.0f);
    glEnd();
    glBindTexture(GL_TEXTURE_2D, 0);
    glDepthMask(GL_TRUE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
}
