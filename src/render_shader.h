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
} GlCaps;

const GlCaps *gl_caps(void);
int  gl_has_extension(const char *name);
/* OpenGlHelper.shadersSupported with the framebuffers usable (isFramebufferEnabled: the fboEnable option) */
int  sg_supported(void);
/* GlStateManager.tryBlendFuncSeparate (glBlendFunc when the driver has no separate blending) */
void gl_blend_func_separate(int src_rgb, int dst_rgb, int src_a, int dst_a);
/* OpenGlHelper.setActiveTexture (unit 0 = GL_TEXTURE0); a no-op without multitexture */
void gl_active_texture(int unit);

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
