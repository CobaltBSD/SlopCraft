/* render_terrain_glsl.c - UltraFPS: the terrain layers through a small GLSL program and a 16-byte vertex.
 *
 * Vanilla draws terrain with the fixed-function pipeline: the block atlas on unit 0, the lightmap on unit 1 looked up
 * per fragment through a texture matrix, linear fog per fragment, the alpha test; each vertex carries float
 * position, float texture coordinates, a colour and two shorts of lightmap coordinate (DefaultVertexFormats.BLOCK,
 * 28 bytes; 32 here, whose lightmap coordinates are floats). Normal mode does exactly that (render_chunks.c).
 *
 * UltraFPS (docs/parity/ultrafps.md) trades two things for speed and memory on a constrained GPU:
 *
 *   the vertex is 16 bytes instead of 32: position as three shorts in 1/128 of a block relative to the region's
 *     corner (y offset by -128 so the build height fits), texture coordinates as two unsigned shorts in 1/65536 of
 *     the atlas, the lightmap coordinates as two bytes and the colour as four. Model coordinates are multiples of
 *     1/16 of a block and atlas coordinates multiples of a texel of a power-of-two atlas, so both are exact; only
 *     rotated model elements and fluid surface heights round, by at most 1/256 of a block. Region buffers on the
 *     GPU take half the memory, and the vertex fetch half the bandwidth.
 *   the lightmap is looked up once per vertex in the vertex shader and fog is computed per vertex, so the fragment
 *     shader samples one texture instead of two and does no fog distance. A smoothly lit face's light then varies
 *     linearly in colour rather than in light level across a block - the same per-vertex lookup the OpenGL 1.1
 *     fallback already makes (manual, "The lightmap") - and the fog is linear across a triangle, which on terrain
 *     triangles of one block cannot be told apart.
 *
 * Needs GLSL (OpenGL 2.0) and vertex buffers; resolved at run time like every other entry point. Without either,
 * or under SC_GLOFF=terrainshader, UltraFPS draws terrain the normal way. When the driver has no texture units in
 * the vertex stage (MAX_VERTEX_TEXTURE_IMAGE_UNITS 0, some GL 2 parts) the lightmap is looked up per fragment
 * instead, which still saves the vertex bandwidth. Main thread only. */
#include "render_gl.h"
#include "platform.h"
#include "util.h"
#include "render_shader.h"   /* gl_caps: GLSL 1.20 and the core entry points need OpenGL 2.1 */
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#define TSH_VERTEX_SHADER 0x8B31
#define TSH_FRAGMENT_SHADER 0x8B30
#define TSH_COMPILE_STATUS 0x8B81
#define TSH_LINK_STATUS 0x8B82
#define TSH_MAX_VERTEX_TEXTURE_IMAGE_UNITS 0x8B4C
typedef char TshChar;
typedef GLuint (APIENTRY *PFNCreateShader)(GLenum);
typedef void   (APIENTRY *PFNShaderSource)(GLuint, GLsizei, const TshChar *const *, const GLint *);
typedef void   (APIENTRY *PFNCompileShader)(GLuint);
typedef void   (APIENTRY *PFNGetiv)(GLuint, GLenum, GLint *);
typedef void   (APIENTRY *PFNGetInfoLog)(GLuint, GLsizei, GLsizei *, TshChar *);
typedef GLuint (APIENTRY *PFNCreateProgram)(void);
typedef void   (APIENTRY *PFNAttachShader)(GLuint, GLuint);
typedef void   (APIENTRY *PFNBindAttribLocation)(GLuint, GLuint, const TshChar *);
typedef void   (APIENTRY *PFNLinkProgram)(GLuint);
typedef void   (APIENTRY *PFNUseProgram)(GLuint);
typedef GLint  (APIENTRY *PFNGetUniformLocation)(GLuint, const TshChar *);
typedef void   (APIENTRY *PFNUniform1i)(GLint, GLint);
typedef void   (APIENTRY *PFNUniform1f)(GLint, GLfloat);
typedef void   (APIENTRY *PFNVertexAttribPointer)(GLuint, GLint, GLenum, GLboolean, GLsizei, const void *);
typedef void   (APIENTRY *PFNEnableVertexAttribArray)(GLuint);

static struct {
    PFNCreateShader create_shader;
    PFNShaderSource shader_source;
    PFNCompileShader compile_shader;
    PFNGetiv get_shader_iv, get_program_iv;
    PFNGetInfoLog shader_log, program_log;
    PFNCreateProgram create_program;
    PFNAttachShader attach;
    PFNBindAttribLocation bind_attrib;
    PFNLinkProgram link;
    PFNUseProgram use;
    PFNGetUniformLocation uniform_location;
    PFNUniform1i uniform1i;
    PFNUniform1f uniform1f;
    PFNVertexAttribPointer attrib_pointer;
    PFNEnableVertexAttribArray enable_attrib, disable_attrib;
} T;

static GLuint g_prog;
static GLint g_u_fogmode, g_u_alpha_ref;
static int g_tsh = -1;          /* -1 not tried, 0 unavailable, 1 compiled and linked */
static int g_tsh_switch = 1;    /* glx "terrainshader" */

/* attribute locations: 0 must be bound (it aliases gl_Vertex in a compatibility context) */
enum { A_POS = 0, A_COLOR = 1, A_UV = 2, A_LIGHT = 3 };

/* The vertex stage: position back to blocks, the lightmap texel (s = sky, t = block, as render_chunks.c stores the
 * texture) at the coordinates vanilla's texture matrix gives - scale 1/256 after translate 8 - and the fog factor of
 * GL's own equations from gl_Fog, with the eye-plane distance the fixed function uses. */
static const char *VS_VERTEX_LM =
    "#version 120\n"
    "attribute vec3 a_pos;\n"
    "attribute vec4 a_color;\n"
    "attribute vec2 a_uv;\n"
    "attribute vec2 a_light;\n"
    "uniform sampler2D u_lightmap;\n"
    "uniform int u_fogmode;\n"
    "varying vec2 v_uv;\n"
    "varying vec4 v_color;\n"
    "varying float v_fog;\n"
    "void main() {\n"
    "    vec4 eye = gl_ModelViewMatrix * vec4(a_pos * (1.0 / 128.0) + vec3(0.0, 128.0, 0.0), 1.0);\n"
    "    gl_Position = gl_ProjectionMatrix * eye;\n"
    "    vec3 lm = texture2DLod(u_lightmap, (a_light + 8.0) * (1.0 / 256.0), 0.0).rgb;\n"
    "    v_color = vec4(a_color.rgb * lm, a_color.a);\n"
    "    v_uv = a_uv * (1.0 / 65536.0);\n"
    "    float d = abs(eye.z);\n"
    "    if (u_fogmode == 1) v_fog = clamp((gl_Fog.end - d) * gl_Fog.scale, 0.0, 1.0);\n"
    "    else if (u_fogmode == 2) v_fog = clamp(exp(-gl_Fog.density * d), 0.0, 1.0);\n"
    "    else if (u_fogmode == 3) v_fog = clamp(exp(-(gl_Fog.density * d) * (gl_Fog.density * d)), 0.0, 1.0);\n"
    "    else v_fog = 1.0;\n"
    "}\n";
static const char *FS_VERTEX_LM =
    "#version 120\n"
    "uniform sampler2D u_atlas;\n"
    "uniform float u_alpha_ref;\n"
    "varying vec2 v_uv;\n"
    "varying vec4 v_color;\n"
    "varying float v_fog;\n"
    "void main() {\n"
    "    vec4 c = texture2D(u_atlas, v_uv) * v_color;\n"
    "    if (c.a <= u_alpha_ref) discard;\n"
    "    gl_FragColor = vec4(mix(gl_Fog.color.rgb, c.rgb, v_fog), c.a);\n"
    "}\n";
/* the same with the lightmap sampled per fragment, for drivers without vertex texture fetch */
static const char *VS_FRAG_LM =
    "#version 120\n"
    "attribute vec3 a_pos;\n"
    "attribute vec4 a_color;\n"
    "attribute vec2 a_uv;\n"
    "attribute vec2 a_light;\n"
    "uniform int u_fogmode;\n"
    "varying vec2 v_uv;\n"
    "varying vec2 v_lm;\n"
    "varying vec4 v_color;\n"
    "varying float v_fog;\n"
    "void main() {\n"
    "    vec4 eye = gl_ModelViewMatrix * vec4(a_pos * (1.0 / 128.0) + vec3(0.0, 128.0, 0.0), 1.0);\n"
    "    gl_Position = gl_ProjectionMatrix * eye;\n"
    "    v_lm = (a_light + 8.0) * (1.0 / 256.0);\n"
    "    v_color = a_color;\n"
    "    v_uv = a_uv * (1.0 / 65536.0);\n"
    "    float d = abs(eye.z);\n"
    "    if (u_fogmode == 1) v_fog = clamp((gl_Fog.end - d) * gl_Fog.scale, 0.0, 1.0);\n"
    "    else if (u_fogmode == 2) v_fog = clamp(exp(-gl_Fog.density * d), 0.0, 1.0);\n"
    "    else if (u_fogmode == 3) v_fog = clamp(exp(-(gl_Fog.density * d) * (gl_Fog.density * d)), 0.0, 1.0);\n"
    "    else v_fog = 1.0;\n"
    "}\n";
static const char *FS_FRAG_LM =
    "#version 120\n"
    "uniform sampler2D u_atlas;\n"
    "uniform sampler2D u_lightmap;\n"
    "uniform float u_alpha_ref;\n"
    "varying vec2 v_uv;\n"
    "varying vec2 v_lm;\n"
    "varying vec4 v_color;\n"
    "varying float v_fog;\n"
    "void main() {\n"
    "    vec4 c = texture2D(u_atlas, v_uv) * v_color;\n"
    "    if (c.a <= u_alpha_ref) discard;\n"
    "    c.rgb *= texture2D(u_lightmap, v_lm).rgb;\n"
    "    gl_FragColor = vec4(mix(gl_Fog.color.rgb, c.rgb, v_fog), c.a);\n"
    "}\n";

static GLuint compile(GLenum type, const char *src) {
    GLuint s = T.create_shader(type);
    T.shader_source(s, 1, &src, NULL);
    T.compile_shader(s);
    GLint ok = 0;
    T.get_shader_iv(s, TSH_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024] = "";
        T.shader_log(s, sizeof log, NULL, log);
        log_warn("UltraFPS terrain shader: %s shader failed to compile: %s", type == TSH_VERTEX_SHADER ? "vertex" : "fragment", log);
        return 0;
    }
    return s;
}

int tsh_init(int ultrafps) {
    if (g_tsh >= 0) return g_tsh;
    g_tsh = 0;
    if (!ultrafps) return 0;
    glx_register("terrainshader", &g_tsh_switch);
    if (!g_tsh_switch) return 0;
    if (!gl_caps()->glsl120) {   /* the pointers below are no proof on GLX: the version is */
        log_info("UltraFPS: OpenGL below 2.1, terrain drawn by the fixed-function pipeline");
        return 0;
    }
#define TP(field, type, name) T.field = (type)(uintptr_t)plat_gl_proc(name)
    TP(create_shader, PFNCreateShader, "glCreateShader");
    TP(shader_source, PFNShaderSource, "glShaderSource");
    TP(compile_shader, PFNCompileShader, "glCompileShader");
    TP(get_shader_iv, PFNGetiv, "glGetShaderiv");
    TP(get_program_iv, PFNGetiv, "glGetProgramiv");
    TP(shader_log, PFNGetInfoLog, "glGetShaderInfoLog");
    TP(program_log, PFNGetInfoLog, "glGetProgramInfoLog");
    TP(create_program, PFNCreateProgram, "glCreateProgram");
    TP(attach, PFNAttachShader, "glAttachShader");
    TP(bind_attrib, PFNBindAttribLocation, "glBindAttribLocation");
    TP(link, PFNLinkProgram, "glLinkProgram");
    TP(use, PFNUseProgram, "glUseProgram");
    TP(uniform_location, PFNGetUniformLocation, "glGetUniformLocation");
    TP(uniform1i, PFNUniform1i, "glUniform1i");
    TP(uniform1f, PFNUniform1f, "glUniform1f");
    TP(attrib_pointer, PFNVertexAttribPointer, "glVertexAttribPointer");
    TP(enable_attrib, PFNEnableVertexAttribArray, "glEnableVertexAttribArray");
    TP(disable_attrib, PFNEnableVertexAttribArray, "glDisableVertexAttribArray");
#undef TP
    if (!T.create_shader || !T.shader_source || !T.compile_shader || !T.get_shader_iv || !T.get_program_iv ||
        !T.shader_log || !T.program_log || !T.create_program || !T.attach || !T.bind_attrib || !T.link || !T.use ||
        !T.uniform_location || !T.uniform1i || !T.uniform1f || !T.attrib_pointer || !T.enable_attrib || !T.disable_attrib) {
        log_info("UltraFPS: no GLSL, terrain drawn by the fixed-function pipeline");
        return 0;
    }
    GLint vtex = 0;
    glGetIntegerv(TSH_MAX_VERTEX_TEXTURE_IMAGE_UNITS, &vtex);
    int vertex_lm = vtex > 0;
    GLuint vs = compile(TSH_VERTEX_SHADER, vertex_lm ? VS_VERTEX_LM : VS_FRAG_LM);
    GLuint fs = compile(TSH_FRAGMENT_SHADER, vertex_lm ? FS_VERTEX_LM : FS_FRAG_LM);
    if (!vs || !fs) return 0;
    GLuint p = T.create_program();
    T.attach(p, vs);
    T.attach(p, fs);
    T.bind_attrib(p, A_POS, "a_pos");
    T.bind_attrib(p, A_COLOR, "a_color");
    T.bind_attrib(p, A_UV, "a_uv");
    T.bind_attrib(p, A_LIGHT, "a_light");
    T.link(p);
    GLint ok = 0;
    T.get_program_iv(p, TSH_LINK_STATUS, &ok);
    if (!ok) {
        char log[1024] = "";
        T.program_log(p, sizeof log, NULL, log);
        log_warn("UltraFPS terrain shader: the program failed to link: %s", log);
        return 0;
    }
    g_prog = p;
    T.use(p);
    T.uniform1i(T.uniform_location(p, "u_atlas"), 0);
    T.uniform1i(T.uniform_location(p, "u_lightmap"), 1);
    g_u_fogmode = T.uniform_location(p, "u_fogmode");
    g_u_alpha_ref = T.uniform_location(p, "u_alpha_ref");
    T.use(0);
    g_tsh = 1;
    log_info("UltraFPS: terrain through a GLSL program, 16-byte vertices, lightmap per %s", vertex_lm ? "vertex" : "fragment");
    return 1;
}

int tsh_active(void) { return g_tsh == 1; }

void tsh_begin(float alpha_ref) {
    /* the fog rw_setup_fog left on (gl_Fog carries its colour, ends and density; the mode and the switch are not
     * in it); the alpha test is the layer's (GL_GREATER: a fragment survives when its alpha is above ref) */
    int mode = 0;
    if (glIsEnabled(GL_FOG)) {
        GLint m = GL_LINEAR;
        glGetIntegerv(GL_FOG_MODE, &m);
        mode = m == GL_LINEAR ? 1 : m == GL_EXP ? 2 : 3;
    }
    float ref = alpha_ref;
    T.use(g_prog);
    T.uniform1i(g_u_fogmode, mode);
    T.uniform1f(g_u_alpha_ref, ref);
    T.enable_attrib(A_POS);
    T.enable_attrib(A_COLOR);
    T.enable_attrib(A_UV);
    T.enable_attrib(A_LIGHT);
}

void tsh_pointers(void) {
    const GLsizei st = (GLsizei)sizeof(TerrainVertex16);
    T.attrib_pointer(A_POS, 3, GL_SHORT, GL_FALSE, st, (const void *)offsetof(TerrainVertex16, x));
    T.attrib_pointer(A_LIGHT, 2, GL_UNSIGNED_BYTE, GL_FALSE, st, (const void *)offsetof(TerrainVertex16, sky));
    T.attrib_pointer(A_UV, 2, GL_UNSIGNED_SHORT, GL_FALSE, st, (const void *)offsetof(TerrainVertex16, u));
    T.attrib_pointer(A_COLOR, 4, GL_UNSIGNED_BYTE, GL_TRUE, st, (const void *)offsetof(TerrainVertex16, r));
}

void tsh_end(void) {
    T.disable_attrib(A_LIGHT);
    T.disable_attrib(A_UV);
    T.disable_attrib(A_COLOR);
    T.disable_attrib(A_POS);
    T.use(0);
}

static int16_t q16(float v) {
    float r = v * 128.0f;
    r += r < 0.0f ? -0.5f : 0.5f;
    return (int16_t)(r < -32768.0f ? -32768 : r > 32767.0f ? 32767 : (int)r);
}

void tsh_pack(TerrainVertex16 *o, float x, float y, float z, float u, float v, const uint8_t rgba[4], float sky, float blk) {
    o->x = q16(x);
    o->y = q16(y - 128.0f);
    o->z = q16(z);
    float su = u * 65536.0f + 0.5f, sv = v * 65536.0f + 0.5f;
    o->u = (uint16_t)(su < 0.0f ? 0 : su > 65535.0f ? 65535 : (int)su);
    o->v = (uint16_t)(sv < 0.0f ? 0 : sv > 65535.0f ? 65535 : (int)sv);
    o->sky = (uint8_t)(sky < 0.0f ? 0 : sky > 255.0f ? 255 : (int)(sky + 0.5f));
    o->blk = (uint8_t)(blk < 0.0f ? 0 : blk > 255.0f ? 255 : (int)(blk + 0.5f));
    o->r = rgba[0]; o->g = rgba[1]; o->b = rgba[2]; o->a = rgba[3];
}
