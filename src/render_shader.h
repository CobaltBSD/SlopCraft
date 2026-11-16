/* render_shader.h - OpenGlHelper's capability flags and net.minecraft.client.shader (Framebuffer, ShaderGroup, Shader,
 * ShaderManager, ShaderUniform, JsonBlendingMode) on whatever GL the driver offers, resolved at run time. */
#ifndef SC_RENDER_SHADER_H
#define SC_RENDER_SHADER_H

/* OpenGlHelper.initializeTextures: what the context offers beyond OpenGL 1.1 */
typedef struct GlCaps {
    int version;            /* major * 10 + minor */
    int nv_fog_distance;    /* GLContext.getCapabilities().GL_NV_fog_distance (EntityRenderer.setupFog) */
    int blend_square;       /* GL_SRC_COLOR as a source factor: OpenGL 1.4 or NV_blend_square */
    int framebuffer;        /* OpenGlHelper.framebufferSupported */
    int shaders;            /* OpenGlHelper.shadersSupported (framebuffers and GLSL) */
    /* Each from the version or the extension string, never from a non-NULL entry point alone: GLX's
     * glXGetProcAddressARB hands out a stub for any name, so a function pointer proves nothing there. */
    int multitexture;       /* OpenGL 1.3 or ARB_multitexture (glActiveTexture[ARB], glClientActiveTexture[ARB]) */
    int multi_draw;         /* OpenGL 1.4 or EXT_multi_draw_arrays (glMultiDrawArrays[EXT]) */
    int vbo;                /* OpenGL 1.5 or ARB_vertex_buffer_object (vbo_arb: only the ARB-suffixed names) */
    int vbo_arb;
    int copy_buffer;        /* OpenGL 3.1 or ARB_copy_buffer (glCopyBufferSubData) */
    int glsl120;            /* OpenGL 2.1: the core GLSL entry points and #version 120 */
    int blend_equation;     /* OpenGL 1.4 or EXT_blend_minmax (glBlendEquation[EXT]) */
    int blend_func_separate;/* OpenGL 1.4 or EXT_blend_func_separate */
    int blend_color;        /* OpenGL 1.4 or EXT_blend_color (glBlendColor[EXT]) */
    int blit_framebuffer;   /* OpenGL 3.0, ARB_framebuffer_object or EXT_framebuffer_blit */
    int timer_query;        /* OpenGL 3.3 or ARB_timer_query */
} GlCaps;

const GlCaps *gl_caps(void);
int  gl_has_extension(const char *name);
/* plat_gl_proc(core) when the GL has the feature in its core (has_core), else plat_gl_proc(ext) when has_ext (ext may
 * be NULL), else NULL: an entry point only where the version or the extension string says it exists */
void *gl_proc_checked(int has_core, const char *core, int has_ext, const char *ext);
/* OpenGlHelper.shadersSupported with the framebuffers usable (isFramebufferEnabled: the fboEnable option) */
int  sg_supported(void);
/* GlStateManager.tryBlendFuncSeparate (glBlendFunc when the driver has no separate blending) */
void gl_blend_func_separate(int src_rgb, int dst_rgb, int src_a, int dst_a);

typedef struct ShaderGroup ShaderGroup;

#define SG_MAIN (-2)        /* "minecraft:main": the window's own framebuffer */

/* new ShaderGroup(..., mainFramebuffer, location) + createBindFramebuffers(w, h); NULL (and a warning) when the
 * group, a program or a shader fails to load, compile or link, as vanilla's IOException / JsonSyntaxException */
ShaderGroup *sg_load(const char *path, int width, int height);
void sg_free(ShaderGroup *g);
void sg_resize(ShaderGroup *g, int width, int height);     /* createBindFramebuffers, when the window size changed */
void sg_render(ShaderGroup *g, float partial);              /* ShaderGroup.render */
int  sg_target(ShaderGroup *g, const char *name);           /* getFramebufferRaw: an index, or -1 */
void sg_target_clear(ShaderGroup *g, int t);                /* Framebuffer.framebufferClear */
void sg_target_bind(ShaderGroup *g, int t, int viewport);   /* Framebuffer.bindFramebuffer (SG_MAIN: the window) */
void sg_target_draw(ShaderGroup *g, int t, int width, int height);   /* Framebuffer.framebufferRenderExt(w, h, false) */

#endif
