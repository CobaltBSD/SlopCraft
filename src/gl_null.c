/* gl_null.c - OpenGL 1.1 with nothing behind it: the GL the headless build links instead of a driver.
 *
 * The headless client (make headless) and the dedicated server compile with -Isrc/headless, so <GL/gl.h> is
 * src/headless/GL/gl.h - the generated header in which every GL entry point is an inline no-op except the handful
 * declared at its end, which are these. Nothing is rasterised: no vertex, texel or display list ever reaches a
 * pixel, and a screenshot taken from this GL is a flat rectangle of the last glClearColor. What is real is the
 * state the client reads back and then acts on, because that is what decides which code paths a headless run takes:
 *
 *   the matrix stack     glPushMatrix / glTranslatef / glRotatef / glOrtho / glFrustum and friends multiply real
 *                        4x4s, and glGetFloatv(GL_MODELVIEW_MATRIX / GL_PROJECTION_MATRIX) hands them back. So
 *                        frustum_from_gl builds the true frustum and the chunk renderer's visibility pass, its
 *                        back-face groups and every other "where is the camera looking" decision behave exactly as
 *                        they do on a GPU - only the drawing at the end of them is missing.
 *   enable / fog / shade glIsEnabled and glGetFloatv(GL_FOG_*) answer what was last set, so the renderers that save
 *                        a piece of state, change it and restore it (render_mobs, render_tile, render_glint, ...)
 *                        restore what they actually saved instead of zeroes.
 *   names                glGenTextures / glGenLists hand out distinct non-zero names and never reuse one, so the
 *                        client's own texture and display list bookkeeping is exercised.
 *   strings              glGetString never returns NULL: game.c logs it and the F3 screen prints it with %s.
 *   glClear/glReadPixels share one colour, so the "shot" script op and --screenshot write a defined image rather
 *                        than uninitialised heap. The image is that one colour - usually the sky / fog colour the
 *                        frame cleared to, which is real output, but it is not a picture of the world.
 *
 * Deliberately not here: a rasteriser. The client drives 113 distinct GL entry points across the full fixed-function
 * pipeline (immediate mode, client arrays, display lists, multitexture, alpha/depth/stencil, fog, lighting,
 * blending); a software implementation of that is its own project and could not be checked against a real driver
 * from inside this one. If real pixels are ever wanted headlessly, this file is the single object to replace with
 * an OSMesa (or similar) shim - nothing else in the build knows the difference. */

#ifdef _WIN32
#include <windows.h>
#endif
#include <GL/gl.h>

#include <math.h>
#include <string.h>

#ifndef GL_BGR
#define GL_BGR 0x80E0
#endif
#ifndef GL_BGRA
#define GL_BGRA 0x80E1
#endif

/* ------------------------------------------------------------------ matrix stack */

enum { MAT_STACK = 64 };

static float g_mat[3][MAT_STACK][16];   /* [0] modelview, [1] projection, [2] texture */
static int g_top[3];
static int g_which;                     /* index into g_mat */
static GLenum g_matrix_mode = GL_MODELVIEW;
static int g_mat_init;

static void mat_identity(float *m) {
    memset(m, 0, 16 * sizeof *m);
    m[0] = m[5] = m[10] = m[15] = 1.0f;
}

static void mat_init(void) {
    if (g_mat_init) return;
    g_mat_init = 1;
    for (int i = 0; i < 3; i++) mat_identity(g_mat[i][0]);
}

static float *cur(void) { mat_init(); return g_mat[g_which][g_top[g_which]]; }

/* out = a * b, column major (out may alias a) */
static void mat_mul(float *out, const float *a, const float *b) {
    float r[16];
    for (int c = 0; c < 4; c++)
        for (int row = 0; row < 4; row++) {
            float s = 0.0f;
            for (int k = 0; k < 4; k++) s += a[k * 4 + row] * b[c * 4 + k];
            r[c * 4 + row] = s;
        }
    memcpy(out, r, sizeof r);
}

static void mat_post(const float *m) { float *c = cur(); mat_mul(c, c, m); }

void APIENTRY glMatrixMode(GLenum mode) {
    g_matrix_mode = mode;
    g_which = mode == GL_PROJECTION ? 1 : mode == GL_TEXTURE ? 2 : 0;
}

void APIENTRY glLoadIdentity(void) { mat_identity(cur()); }

void APIENTRY glLoadMatrixf(const GLfloat *m) { if (m) memcpy(cur(), m, 16 * sizeof *m); }

void APIENTRY glLoadMatrixd(const GLdouble *m) {
    float f[16];
    if (!m) return;
    for (int i = 0; i < 16; i++) f[i] = (float)m[i];
    glLoadMatrixf(f);
}

void APIENTRY glMultMatrixf(const GLfloat *m) { if (m) mat_post(m); }

void APIENTRY glMultMatrixd(const GLdouble *m) {
    float f[16];
    if (!m) return;
    for (int i = 0; i < 16; i++) f[i] = (float)m[i];
    mat_post(f);
}

/* An overflowing push keeps the top matrix rather than walking off the array: GL would raise GL_STACK_OVERFLOW and
 * leave the stack alone, and the client never checks. */
void APIENTRY glPushMatrix(void) {
    mat_init();
    if (g_top[g_which] + 1 >= MAT_STACK) return;
    memcpy(g_mat[g_which][g_top[g_which] + 1], g_mat[g_which][g_top[g_which]], 16 * sizeof(float));
    g_top[g_which]++;
}

void APIENTRY glPopMatrix(void) {
    mat_init();
    if (g_top[g_which] > 0) g_top[g_which]--;
}

void APIENTRY glTranslatef(GLfloat x, GLfloat y, GLfloat z) {
    float m[16];
    mat_identity(m);
    m[12] = x; m[13] = y; m[14] = z;
    mat_post(m);
}

void APIENTRY glTranslated(GLdouble x, GLdouble y, GLdouble z) { glTranslatef((GLfloat)x, (GLfloat)y, (GLfloat)z); }

void APIENTRY glScalef(GLfloat x, GLfloat y, GLfloat z) {
    float m[16];
    mat_identity(m);
    m[0] = x; m[5] = y; m[10] = z;
    mat_post(m);
}

void APIENTRY glScaled(GLdouble x, GLdouble y, GLdouble z) { glScalef((GLfloat)x, (GLfloat)y, (GLfloat)z); }

void APIENTRY glRotatef(GLfloat angle, GLfloat x, GLfloat y, GLfloat z) {
    float m[16], len = (float)sqrt((double)(x * x + y * y + z * z));
    double a = (double)angle * 3.14159265358979323846 / 180.0;
    float c = (float)cos(a), s = (float)sin(a), t;
    if (len <= 0.0f) return;
    x /= len; y /= len; z /= len;
    t = 1.0f - c;
    mat_identity(m);
    m[0] = t * x * x + c;      m[4] = t * x * y - s * z;  m[8]  = t * x * z + s * y;
    m[1] = t * x * y + s * z;  m[5] = t * y * y + c;      m[9]  = t * y * z - s * x;
    m[2] = t * x * z - s * y;  m[6] = t * y * z + s * x;  m[10] = t * z * z + c;
    mat_post(m);
}

void APIENTRY glRotated(GLdouble angle, GLdouble x, GLdouble y, GLdouble z) {
    glRotatef((GLfloat)angle, (GLfloat)x, (GLfloat)y, (GLfloat)z);
}

void APIENTRY glOrtho(GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f) {
    float m[16];
    if (r == l || t == b || f == n) return;
    mat_identity(m);
    m[0] = (float)(2.0 / (r - l));
    m[5] = (float)(2.0 / (t - b));
    m[10] = (float)(-2.0 / (f - n));
    m[12] = (float)(-(r + l) / (r - l));
    m[13] = (float)(-(t + b) / (t - b));
    m[14] = (float)(-(f + n) / (f - n));
    mat_post(m);
}

void APIENTRY glFrustum(GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f) {
    float m[16];
    if (r == l || t == b || f == n || n <= 0.0 || f <= 0.0) return;
    memset(m, 0, sizeof m);
    m[0] = (float)(2.0 * n / (r - l));
    m[5] = (float)(2.0 * n / (t - b));
    m[8] = (float)((r + l) / (r - l));
    m[9] = (float)((t + b) / (t - b));
    m[10] = (float)(-(f + n) / (f - n));
    m[11] = -1.0f;
    m[14] = (float)(-2.0 * f * n / (f - n));
    mat_post(m);
}

/* ------------------------------------------------------------------ enable / fog / shade / clear state */

/* The client enables a few dozen caps at most; a flat set beats a table of every GL enum. */
enum { MAX_CAPS = 128, ATTRIB_STACK = 32 };

typedef struct {
    GLenum caps[MAX_CAPS];
    int ncaps;
    float fog_color[4], fog_start, fog_end, fog_density;
    GLint fog_mode;
    GLenum shade;
    float clear[4];
    GLint viewport[4];
} GLState;

static GLState S = {
    { 0 }, 0,
    { 0.0f, 0.0f, 0.0f, 0.0f }, 0.0f, 1.0f, 1.0f,
    GL_EXP,
    GL_SMOOTH,
    { 0.0f, 0.0f, 0.0f, 0.0f },
    { 0, 0, 0, 0 }
};

static GLState g_attrib[ATTRIB_STACK];
static int g_attrib_top;

static int cap_index(GLenum cap) {
    for (int i = 0; i < S.ncaps; i++) if (S.caps[i] == cap) return i;
    return -1;
}

void APIENTRY glEnable(GLenum cap) {
    if (cap_index(cap) >= 0 || S.ncaps >= MAX_CAPS) return;
    S.caps[S.ncaps++] = cap;
}

void APIENTRY glDisable(GLenum cap) {
    int i = cap_index(cap);
    if (i < 0) return;
    S.caps[i] = S.caps[--S.ncaps];
}

GLboolean APIENTRY glIsEnabled(GLenum cap) { return (GLboolean)(cap_index(cap) >= 0 ? GL_TRUE : GL_FALSE); }

/* The whole state goes on the stack whatever `mask` asks for: it is a handful of words, and the client only ever
 * pushes bits this struct covers (GL_ENABLE_BIT, GL_COLOR_BUFFER_BIT, GL_DEPTH_BUFFER_BIT, GL_VIEWPORT_BIT, ...). */
void APIENTRY glPushAttrib(GLbitfield mask) {
    (void)mask;
    if (g_attrib_top >= ATTRIB_STACK) return;
    g_attrib[g_attrib_top++] = S;
}

void APIENTRY glPopAttrib(void) {
    if (g_attrib_top <= 0) return;
    S = g_attrib[--g_attrib_top];
}

void APIENTRY glShadeModel(GLenum mode) { S.shade = mode; }

void APIENTRY glFogf(GLenum pname, GLfloat param) {
    switch (pname) {
    case GL_FOG_START:   S.fog_start = param; break;
    case GL_FOG_END:     S.fog_end = param; break;
    case GL_FOG_DENSITY: S.fog_density = param; break;
    case GL_FOG_MODE:    S.fog_mode = (GLint)param; break;
    default: break;
    }
}

void APIENTRY glFogi(GLenum pname, GLint param) {
    if (pname == GL_FOG_MODE) S.fog_mode = param;
    else glFogf(pname, (GLfloat)param);
}

void APIENTRY glFogfv(GLenum pname, const GLfloat *params) {
    if (!params) return;
    if (pname == GL_FOG_COLOR) memcpy(S.fog_color, params, sizeof S.fog_color);
    else glFogf(pname, params[0]);
}

void APIENTRY glFogiv(GLenum pname, const GLint *params) {
    if (!params) return;
    if (pname == GL_FOG_COLOR)
        for (int i = 0; i < 4; i++) S.fog_color[i] = (float)params[i] / 2147483647.0f;
    else glFogi(pname, params[0]);
}

void APIENTRY glViewport(GLint x, GLint y, GLsizei w, GLsizei h) {
    S.viewport[0] = x; S.viewport[1] = y; S.viewport[2] = (GLint)w; S.viewport[3] = (GLint)h;
}

/* ------------------------------------------------------------------ the one-colour framebuffer */

static float g_fb[4];   /* what glReadPixels reports: the colour of the last glClear */

void APIENTRY glClearColor(GLclampf r, GLclampf g, GLclampf b, GLclampf a) {
    S.clear[0] = r; S.clear[1] = g; S.clear[2] = b; S.clear[3] = a;
}

void APIENTRY glClear(GLbitfield mask) {
    if (mask & GL_COLOR_BUFFER_BIT) memcpy(g_fb, S.clear, sizeof g_fb);
}

static unsigned char to_byte(float v) {
    if (v <= 0.0f) return 0;
    if (v >= 1.0f) return 255;
    return (unsigned char)(v * 255.0f + 0.5f);
}

/* Fills the caller's rectangle with the framebuffer colour, tightly packed. Every caller in the tree sets
 * GL_PACK_ALIGNMENT to 1 and asks for 4-byte pixels, for which packing makes no difference anyway. A format this
 * does not know is zero filled rather than left alone: never hand back uninitialised memory. */
void APIENTRY glReadPixels(GLint x, GLint y, GLsizei width, GLsizei height,
                           GLenum format, GLenum type, GLvoid *pixels) {
    unsigned char px[4], *p = (unsigned char *)pixels;
    size_t n = (size_t)(width > 0 ? width : 0) * (size_t)(height > 0 ? height : 0), bpp;
    (void)x; (void)y;
    if (!p || !n) return;
    px[0] = to_byte(g_fb[0]); px[1] = to_byte(g_fb[1]); px[2] = to_byte(g_fb[2]); px[3] = to_byte(g_fb[3]);
    switch (format) {
    case GL_RGBA: bpp = 4; break;
    case GL_RGB:  bpp = 3; break;
    case GL_BGRA: bpp = 4; { unsigned char t = px[0]; px[0] = px[2]; px[2] = t; } break;
    case GL_BGR:  bpp = 3; { unsigned char t = px[0]; px[0] = px[2]; px[2] = t; } break;
    default:      bpp = 0; break;
    }
    if (type != GL_UNSIGNED_BYTE) bpp = 0;
    if (!bpp) {   /* unknown packing: we cannot say what a pixel looks like, so say nothing at all, loudly */
        memset(p, 0, n * 4);
        return;
    }
    for (size_t i = 0; i < n; i++) memcpy(p + i * bpp, px, bpp);
}

/* ------------------------------------------------------------------ names */

static GLuint g_next_texture = 1, g_next_list = 1;
static GLuint g_bound_texture;

void APIENTRY glGenTextures(GLsizei n, GLuint *textures) {
    if (!textures) return;
    for (GLsizei i = 0; i < n; i++) textures[i] = g_next_texture++;
}

void APIENTRY glDeleteTextures(GLsizei n, const GLuint *textures) {
    if (!textures) return;
    for (GLsizei i = 0; i < n; i++) if (textures[i] == g_bound_texture) g_bound_texture = 0;
}

void APIENTRY glBindTexture(GLenum target, GLuint texture) { (void)target; g_bound_texture = texture; }

GLuint APIENTRY glGenLists(GLsizei range) {
    GLuint base;
    if (range <= 0) return 0;
    base = g_next_list;
    g_next_list += (GLuint)range;
    return base;
}

void APIENTRY glDeleteLists(GLuint list, GLsizei range) { (void)list; (void)range; }

/* ------------------------------------------------------------------ texture images and the proxy query */

/* models_gl_max_texture_size offers ever smaller squares to GL_PROXY_TEXTURE_2D and takes the first the driver
 * accepts. Accept everything, so it settles on the same 16384 it falls back to without a context. */
static GLint g_proxy_w, g_proxy_h;

void APIENTRY glTexImage2D(GLenum target, GLint level, GLint internalformat, GLsizei width, GLsizei height,
                           GLint border, GLenum format, GLenum type, const GLvoid *pixels) {
    (void)level; (void)internalformat; (void)border; (void)format; (void)type; (void)pixels;
    if (target == GL_PROXY_TEXTURE_2D) { g_proxy_w = (GLint)width; g_proxy_h = (GLint)height; }
}

void APIENTRY glGetTexLevelParameteriv(GLenum target, GLint level, GLenum pname, GLint *params) {
    (void)level;
    if (!params) return;
    *params = 0;
    if (target != GL_PROXY_TEXTURE_2D) return;
    if (pname == GL_TEXTURE_WIDTH) *params = g_proxy_w;
    else if (pname == GL_TEXTURE_HEIGHT) *params = g_proxy_h;
}

/* ------------------------------------------------------------------ queries */

GLenum APIENTRY glGetError(void) { return GL_NO_ERROR; }

const GLubyte *APIENTRY glGetString(GLenum name) {
    switch (name) {
    case GL_VENDOR:     return (const GLubyte *)"SlopCraft";
    case GL_RENDERER:   return (const GLubyte *)"null GL (headless build, nothing is rasterised)";
    case GL_VERSION:    return (const GLubyte *)"1.1.0 SlopCraft headless";
    case GL_EXTENSIONS: return (const GLubyte *)"";
    default:            return (const GLubyte *)"";
    }
}

/* Returns the number of components written, 0 when pname is not one the client asks for. */
static int query_float(GLenum pname, float *out) {
    switch (pname) {
    case GL_MODELVIEW_MATRIX:  mat_init(); memcpy(out, g_mat[0][g_top[0]], 16 * sizeof *out); return 16;
    case GL_PROJECTION_MATRIX: mat_init(); memcpy(out, g_mat[1][g_top[1]], 16 * sizeof *out); return 16;
    case GL_TEXTURE_MATRIX:    mat_init(); memcpy(out, g_mat[2][g_top[2]], 16 * sizeof *out); return 16;
    case GL_FOG_COLOR:         memcpy(out, S.fog_color, 4 * sizeof *out); return 4;
    case GL_COLOR_CLEAR_VALUE: memcpy(out, S.clear, 4 * sizeof *out); return 4;
    case GL_FOG_START:         out[0] = S.fog_start; return 1;
    case GL_FOG_END:           out[0] = S.fog_end; return 1;
    case GL_FOG_DENSITY:       out[0] = S.fog_density; return 1;
    case GL_FOG_MODE:          out[0] = (float)S.fog_mode; return 1;
    case GL_SHADE_MODEL:       out[0] = (float)S.shade; return 1;
    case GL_MATRIX_MODE:       out[0] = (float)g_matrix_mode; return 1;
    case GL_VIEWPORT:
        for (int i = 0; i < 4; i++) out[i] = (float)S.viewport[i];
        return 4;
    /* The framebuffer this GL describes: 8 bits a channel, a 24 bit depth buffer and a stencil, so the client takes
     * the same branches a normal desktop pixel format gives it (render_mobs checks GL_STENCIL_BITS before using the
     * stencil). Nothing is drawn through any of them. */
    case GL_RED_BITS: case GL_GREEN_BITS: case GL_BLUE_BITS: case GL_ALPHA_BITS: out[0] = 8.0f; return 1;
    case GL_DEPTH_BITS:   out[0] = 24.0f; return 1;
    case GL_STENCIL_BITS: out[0] = 8.0f; return 1;
    case GL_MAX_TEXTURE_SIZE: out[0] = 16384.0f; return 1;
    case GL_MAX_MODELVIEW_STACK_DEPTH: case GL_MAX_PROJECTION_STACK_DEPTH:
    case GL_MAX_TEXTURE_STACK_DEPTH: out[0] = (float)MAT_STACK; return 1;
    case GL_TEXTURE_BINDING_2D: out[0] = (float)g_bound_texture; return 1;
    default: return 0;
    }
}

void APIENTRY glGetFloatv(GLenum pname, GLfloat *params) {
    if (!params) return;
    if (!query_float(pname, params)) params[0] = 0.0f;
}

void APIENTRY glGetDoublev(GLenum pname, GLdouble *params) {
    float v[16];
    int n = params ? query_float(pname, v) : 0;
    if (!params) return;
    if (!n) { params[0] = 0.0; return; }
    for (int i = 0; i < n; i++) params[i] = (GLdouble)v[i];
}

void APIENTRY glGetIntegerv(GLenum pname, GLint *params) {
    float v[16];
    int n = params ? query_float(pname, v) : 0;
    if (!params) return;
    if (!n) { params[0] = 0; return; }
    for (int i = 0; i < n; i++) params[i] = (GLint)v[i];
}

void APIENTRY glGetBooleanv(GLenum pname, GLboolean *params) {
    float v[16];
    int n = params ? query_float(pname, v) : 0;
    if (!params) return;
    if (!n) { params[0] = (GLboolean)GL_FALSE; return; }
    for (int i = 0; i < n; i++) params[i] = (GLboolean)(v[i] != 0.0f ? GL_TRUE : GL_FALSE);
}
