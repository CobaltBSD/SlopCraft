/* gl_fixed_state.inc - the fixed-function GL state both of this tree's own GLs keep the same way: the matrix
 * stacks, fog, the shade model, the clear colour, the viewport, the GL_PROXY_TEXTURE_2D answer and the glGet*
 * family. src/gl_null.c (keeps state, rasterises nothing) and src/gl_soft.c (the software rasteriser) can never be
 * linked together - both define the gl* entry points - so the shared part is this file, which each includes once,
 * rather than an object of its own. Everything the two do differently stays in them: glEnable / glDisable (the soft
 * GL keeps GL_TEXTURE_2D per texture unit), glPushAttrib / glPopAttrib (the soft GL honours the mask), glClear,
 * the textures, the display lists, glReadPixels and glGetString.
 *
 * What the including file provides first:
 *   GLFS_MATRICES        how many matrix stacks: modelview, projection, then the texture matrices
 *   GLFS_TEXTURE_MATRIX  the stack glMatrixMode(GL_TEXTURE) selects (an expression; the soft GL's is per unit)
 *   GLState S            its state, with at least the fields caps[MAX_CAPS], ncaps, fog_mode, fog_color[4],
 *                        fog_start, fog_end, fog_density, shade, clear[4] and viewport[4]; MAX_CAPS and
 *                        ATTRIB_STACK below size its arrays, so the struct comes after this file's first part
 *                        (the backend includes this file in two halves: GLFS_PART 1 before its GLState, 2 after)
 *   query_float          its own glGet answers, falling back to fixed_query_float for the shared ones
 *
 * Nothing here is on a per-pixel path: the soft GL reads the current matrices once per vertex batch. */

#if GLFS_PART == 1

enum { MAT_STACK = 64 };
enum { MAX_CAPS = 128, ATTRIB_STACK = 32 };   /* the client enables a few dozen caps at most: a flat set will do */

/* ================================================================= matrices */

static float g_mat[GLFS_MATRICES][MAT_STACK][16];
static int g_top[GLFS_MATRICES];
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
    for (int i = 0; i < GLFS_MATRICES; i++) mat_identity(g_mat[i][0]);
}

static float *cur(void) { mat_init(); return g_mat[g_which][g_top[g_which]]; }
static const float *mat_of(int which) { mat_init(); return g_mat[which][g_top[which]]; }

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

static void select_matrix(void) {
    g_which = g_matrix_mode == GL_PROJECTION ? 1 : g_matrix_mode == GL_TEXTURE ? GLFS_TEXTURE_MATRIX : 0;
}

void APIENTRY glMatrixMode(GLenum mode) { g_matrix_mode = mode; select_matrix(); }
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

void APIENTRY glPopMatrix(void) { mat_init(); if (g_top[g_which] > 0) g_top[g_which]--; }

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

#elif GLFS_PART == 2

/* ================================================================= enables, fog, shade, viewport, clear colour */

static int cap_index(GLenum cap) {
    for (int i = 0; i < S.ncaps; i++) if (S.caps[i] == cap) return i;
    return -1;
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

void APIENTRY glClearColor(GLclampf r, GLclampf g, GLclampf b, GLclampf a) {
    S.clear[0] = r; S.clear[1] = g; S.clear[2] = b; S.clear[3] = a;
}

/* A colour channel as a byte. NaN is 0 too: the float to integer conversion of a NaN is undefined in C, and the
 * conversion instructions disagree on it (x86's gives a value whose low byte is 0, RISC-V's one whose low byte is
 * 255). */
static uint8_t to_byte(float v) {
    if (!(v > 0.0f)) return 0;
    if (v >= 1.0f) return 255;
    return (uint8_t)(v * 255.0f + 0.5f);
}

/* ================================================================= the proxy texture */

/* models_gl_max_texture_size offers ever smaller squares to GL_PROXY_TEXTURE_2D and takes the first the driver
 * accepts. Both GLs accept everything - glTexImage2D records the size - so it settles on the same 16384 it falls
 * back to without a context, and the atlas is stitched exactly as it is against a real driver. */
static GLint g_proxy_w, g_proxy_h;

void APIENTRY glGetTexLevelParameteriv(GLenum target, GLint level, GLenum pname, GLint *params) {
    (void)level;
    if (!params) return;
    *params = 0;
    if (target != GL_PROXY_TEXTURE_2D) return;
    if (pname == GL_TEXTURE_WIDTH) *params = g_proxy_w;
    else if (pname == GL_TEXTURE_HEIGHT) *params = g_proxy_h;
}

/* ================================================================= queries */

GLenum APIENTRY glGetError(void) { return GL_NO_ERROR; }

/* The answers both GLs give alike. Returns the number of components written, 0 when pname is not one of them. */
static int fixed_query_float(GLenum pname, float *out) {
    switch (pname) {
    case GL_MODELVIEW_MATRIX:  memcpy(out, mat_of(0), 16 * sizeof *out); return 16;
    case GL_PROJECTION_MATRIX: memcpy(out, mat_of(1), 16 * sizeof *out); return 16;
    case GL_TEXTURE_MATRIX:    memcpy(out, mat_of(GLFS_TEXTURE_MATRIX), 16 * sizeof *out); return 16;
    case GL_FOG_COLOR:         memcpy(out, S.fog_color, 4 * sizeof *out); return 4;
    case GL_COLOR_CLEAR_VALUE: memcpy(out, S.clear, 4 * sizeof *out); return 4;
    case GL_FOG_START:         out[0] = S.fog_start; return 1;
    case GL_FOG_END:           out[0] = S.fog_end; return 1;
    case GL_FOG_DENSITY:       out[0] = S.fog_density; return 1;
    case GL_FOG_MODE:          out[0] = (float)S.fog_mode; return 1;
    case GL_SHADE_MODEL:       out[0] = (float)S.shade; return 1;
    case GL_MATRIX_MODE:       out[0] = (float)g_matrix_mode; return 1;
    case GL_VIEWPORT:          for (int i = 0; i < 4; i++) out[i] = (float)S.viewport[i]; return 4;
    /* 8 bits a channel and a 24 bit depth buffer, so the client takes the branches a normal desktop pixel format
     * gives it (the stencil is each GL's own answer) */
    case GL_RED_BITS: case GL_GREEN_BITS: case GL_BLUE_BITS: case GL_ALPHA_BITS: out[0] = 8.0f; return 1;
    case GL_DEPTH_BITS:        out[0] = 24.0f; return 1;
    case GL_MAX_TEXTURE_SIZE:  out[0] = 16384.0f; return 1;
    case GL_MAX_MODELVIEW_STACK_DEPTH: case GL_MAX_PROJECTION_STACK_DEPTH:
    case GL_MAX_TEXTURE_STACK_DEPTH: out[0] = (float)MAT_STACK; return 1;
    default: return 0;
    }
}

/* the including file's: its own answers first, then fixed_query_float */
static int query_float(GLenum pname, float *out);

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

#else
#error "gl_fixed_state.inc: define GLFS_PART as 1 or 2 before including it"
#endif
