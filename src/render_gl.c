/* render_gl.c - immediate mode collected into arrays (see render_gl.h). */
#include "render_gl.h"
#include "util.h"
#include "platform.h"
#include "render_shader.h"   /* gl_caps: timer queries only where the GL has them */
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#  include <windows.h>
#  if defined(__x86_64__) || defined(_M_X64)
#    include <intrin.h>   /* __rdtsc */
#  endif
#else
#  include <time.h>
#endif

RbState g_rb;

/* ---- the switches */
#define GLX_MAX 32
static struct { const char *name; int *flag; } g_glx[GLX_MAX];
static int g_glx_n;

void glx_register(const char *name, int *flag) {
    for (int i = 0; i < g_glx_n; i++) if (!strcmp(g_glx[i].name, name)) return;
    if (g_glx_n == GLX_MAX) return;
    g_glx[g_glx_n].name = name;
    g_glx[g_glx_n].flag = flag;
    g_glx_n++;
    *flag = 1;
    const char *off = getenv("SC_GLOFF");   /* "batch,terrainshader": a comma-separated list of paths left off */
    size_t l = strlen(name);
    for (const char *p = off; p && *p; ) {
        const char *e = strchr(p, ',');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        if (n == l && !strncmp(p, name, l)) { *flag = 0; log_info("glpath: %s off (SC_GLOFF)", name); }
        p = e ? e + 1 : NULL;
    }
}

int glx_switch(const char *name, int on) {
    for (int i = 0; i < g_glx_n; i++)
        if (!strcmp(g_glx[i].name, name)) { *g_glx[i].flag = on != 0; return 1; }
    return 0;
}

static int g_rb_on = -1;

int rb_enabled(void) {
    if (g_rb_on < 0) glx_register("batch", &g_rb_on);
    return g_rb_on;
}

void rb_grow_(void) {
    g_rb.cap = g_rb.cap ? g_rb.cap * 2 : 4096;
    g_rb.v = xrealloc(g_rb.v, sizeof(RbVertex) * (size_t)g_rb.cap);
}

/* The first call of an attribute inside the batch, after vertices that did not set it: in immediate mode those
 * took GL's current value, so they get it here too. Rare (a colour change after the first vertex of a run). */
void rb_first_(unsigned attr) {
    g_rb.used |= attr;
    if (!g_rb.n) return;
    GLfloat c[4] = {0, 0, 0, 1};
    if (attr == RB_COLOR) glGetFloatv(GL_CURRENT_COLOR, c);
    else if (attr == RB_TEX) glGetFloatv(GL_CURRENT_TEXTURE_COORDS, c);
    else glGetFloatv(GL_CURRENT_NORMAL, c);
    for (int i = 0; i < g_rb.n; i++) {
        RbVertex *p = &g_rb.v[i];
        if (attr == RB_COLOR) { p->r = c[0]; p->g = c[1]; p->b = c[2]; p->a = c[3]; }
        else if (attr == RB_TEX) { p->u = c[0]; p->v = c[1]; }
        else { p->nx = c[0]; p->ny = c[1]; p->nz = c[2]; }
    }
}

void rb_begin(GLenum mode) {
    if (g_rb.open) rb_end();
    if (!rb_enabled()) { glBegin(mode); return; }
    g_rb.open = 1;
    g_rb.mode = mode;
    g_rb.n = 0;
    g_rb.used = 0;
}

void rb_end(void) {
    if (!g_rb.open) { glEnd(); return; }
    g_rb.open = 0;
    unsigned used = g_rb.used;
    if (g_rb.n > 0) {
        const RbVertex *v = g_rb.v;
        const GLsizei st = (GLsizei)sizeof(RbVertex);
        glEnableClientState(GL_VERTEX_ARRAY);
        glVertexPointer(3, GL_FLOAT, st, &v->x);
        if (used & RB_COLOR) { glEnableClientState(GL_COLOR_ARRAY); glColorPointer(4, GL_FLOAT, st, &v->r); }
        if (used & RB_TEX) { glEnableClientState(GL_TEXTURE_COORD_ARRAY); glTexCoordPointer(2, GL_FLOAT, st, &v->u); }
        if (used & RB_NORMAL) { glEnableClientState(GL_NORMAL_ARRAY); glNormalPointer(GL_FLOAT, st, &v->nx); }
        glDrawArrays(g_rb.mode, 0, g_rb.n);
        if (used & RB_NORMAL) glDisableClientState(GL_NORMAL_ARRAY);
        if (used & RB_TEX) glDisableClientState(GL_TEXTURE_COORD_ARRAY);
        if (used & RB_COLOR) glDisableClientState(GL_COLOR_ARRAY);
        glDisableClientState(GL_VERTEX_ARRAY);
    }
    /* immediate mode leaves the last value of each attribute current; arrays leave it undefined */
    const RbVertex *c = &g_rb.cur;
    if (used & RB_COLOR) glColor4f(c->r, c->g, c->b, c->a);
    if (used & RB_TEX) glTexCoord2f(c->u, c->v);
    if (used & RB_NORMAL) glNormal3f(c->nx, c->ny, c->nz);
    g_rb.n = 0;
    g_rb.used = 0;
}

/* ---- the depth buffer reset to 1.0 by a quad instead of glClear (render_gl.h, glx_clear) */
#define SC_DRAW_FRAMEBUFFER_BINDING 0x8CA6
#define SC_CURRENT_PROGRAM 0x8B8D
#define SC_SAMPLE_ALPHA_TO_COVERAGE 0x809E
static int g_dq_on = -1;

void glx_clear(GLbitfield mask) {
    if (g_dq_on < 0) {
        glx_register("depthquad", &g_dq_on);
#if !defined(_WIN32) || defined(SC_SOFTGL)
        g_dq_on = 0;   /* measured on one Windows driver only; the software rasteriser has no depth range */
#endif
    }
    if (!g_dq_on || g_rb.open || !(mask & GL_DEPTH_BUFFER_BIT)) { glClear(mask); return; }
    const GlCaps *caps = gl_caps();
    GLint vp[4], fb = 0, prog = 0, pm[2] = {GL_FILL, GL_FILL};
    GLboolean dmask = GL_TRUE;
    int w = 0, h = 0;
    plat_get_size(&w, &h);
    glGetIntegerv(GL_VIEWPORT, vp);
    glGetBooleanv(GL_DEPTH_WRITEMASK, &dmask);
    glGetIntegerv(GL_POLYGON_MODE, pm);
    if (caps->version >= 30) glGetIntegerv(SC_DRAW_FRAMEBUFFER_BINDING, &fb);
    if (caps->version >= 20) glGetIntegerv(SC_CURRENT_PROGRAM, &prog);
    int plain = dmask && vp[0] == 0 && vp[1] == 0 && vp[2] == w && vp[3] == h && w > 0 && h > 0 && fb == 0 &&
                prog == 0 && pm[0] == GL_FILL && pm[1] == GL_FILL && !glIsEnabled(GL_STENCIL_TEST) &&
                !glIsEnabled(GL_POLYGON_OFFSET_FILL) && !glIsEnabled(GL_POLYGON_STIPPLE) && (caps->version < 13 || !glIsEnabled(SC_SAMPLE_ALPHA_TO_COVERAGE));
    for (int i = 0; i < 6 && plain; i++) plain = !glIsEnabled(GL_CLIP_PLANE0 + (GLenum)i);
    int cull = plain && glIsEnabled(GL_CULL_FACE);
    GLint cull_mode = GL_BACK, front = GL_CCW;
    if (cull) {
        glGetIntegerv(GL_CULL_FACE_MODE, &cull_mode);
        glGetIntegerv(GL_FRONT_FACE, &front);
        if (cull_mode == GL_FRONT_AND_BACK) plain = 0;
    }
    if (!plain) { glClear(mask); return; }
    /* the other buffers by glClear (a colour clear alone costs this driver half what one with depth does) */
    if (mask & ~(GLbitfield)GL_DEPTH_BUFFER_BIT) glClear(mask & ~(GLbitfield)GL_DEPTH_BUFFER_BIT);
    GLboolean cmask[4];
    GLint dfunc = GL_LESS, afunc = GL_ALWAYS, mode = GL_MODELVIEW;
    GLfloat aref = 0.0f, dr[2] = {0.0f, 1.0f}, proj[16], mv[16];
    glGetBooleanv(GL_COLOR_WRITEMASK, cmask);
    glGetIntegerv(GL_DEPTH_FUNC, &dfunc);
    glGetFloatv(GL_DEPTH_RANGE, dr);
    glGetIntegerv(GL_MATRIX_MODE, &mode);
    glGetFloatv(GL_PROJECTION_MATRIX, proj);
    glGetFloatv(GL_MODELVIEW_MATRIX, mv);
    int depth_test = glIsEnabled(GL_DEPTH_TEST), alpha_test = glIsEnabled(GL_ALPHA_TEST);
    if (alpha_test) {
        glGetIntegerv(GL_ALPHA_TEST_FUNC, &afunc);
        glGetFloatv(GL_ALPHA_TEST_REF, &aref);
        glAlphaFunc(GL_ALWAYS, aref);
    }
    if (!depth_test) glEnable(GL_DEPTH_TEST);
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    glDepthFunc(GL_ALWAYS);
    glDepthRange(1.0, 1.0);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    /* counter-clockwise on the window is the front face under GL_CCW; turned round when the face kept is the other */
    int ccw = !cull || ((cull_mode == GL_BACK) == (front == GL_CCW));
    glBegin(GL_QUADS);
    if (ccw) { glVertex2f(-1.0f, -1.0f); glVertex2f(1.0f, -1.0f); glVertex2f(1.0f, 1.0f); glVertex2f(-1.0f, 1.0f); }
    else     { glVertex2f(-1.0f, -1.0f); glVertex2f(-1.0f, 1.0f); glVertex2f(1.0f, 1.0f); glVertex2f(1.0f, -1.0f); }
    glEnd();
    glLoadMatrixf(mv);
    glMatrixMode(GL_PROJECTION);
    glLoadMatrixf(proj);
    glMatrixMode((GLenum)mode);
    glDepthRange(dr[0], dr[1]);
    glDepthFunc((GLenum)dfunc);
    glColorMask(cmask[0], cmask[1], cmask[2], cmask[3]);
    if (!depth_test) glDisable(GL_DEPTH_TEST);
    if (alpha_test) glAlphaFunc((GLenum)afunc, aref);
}

/* ---- SC_GLDEBUG: the driver's own account of the calls it rejects (render_gl.h) */
#define GLD_DEBUG_OUTPUT 0x92E0              /* KHR_debug / OpenGL 4.3 */
#define GLD_DEBUG_OUTPUT_SYNCHRONOUS 0x8242  /* the same value under ARB_debug_output */
#define GLD_DONT_CARE 0x1100
#define GLD_TYPE_ERROR 0x824C
#define GLD_SEVERITY_NOTIFICATION 0x826B
typedef void (APIENTRY *PFNGldProc)(GLenum, GLenum, GLuint, GLenum, GLsizei, const char *, const void *);
typedef void (APIENTRY *PFNGldCallback)(PFNGldProc, const void *);
typedef void (APIENTRY *PFNGldControl)(GLenum, GLenum, GLenum, GLsizei, const GLuint *, GLboolean);
static int g_gld = -1;                       /* 0 off, 1 the callback, 2 the callback and the stage checks */
static int g_gld_checks;                     /* glGetError at every stage: SC_GLDEBUG=2, or no debug output */
static const char *g_gld_stage = "context creation";   /* the last stage gl_debug_check passed */
static struct { GLuint id; GLenum type; int n; } g_gld_seen[64];
static int g_gld_seen_n;

int gl_debug_on(void) {
    if (g_gld < 0) {
        const char *e = getenv("SC_GLDEBUG");
        g_gld = !e || !*e || !strcmp(e, "0") ? 0 : !strcmp(e, "1") ? 1 : 2;
        g_gld_checks = g_gld >= 2;
    }
    return g_gld;
}

static const char *gld_error_name(GLenum e) {
    return e == GL_INVALID_ENUM ? "invalid enumerant" : e == GL_INVALID_VALUE ? "invalid value"
         : e == GL_INVALID_OPERATION ? "invalid operation" : e == GL_STACK_OVERFLOW ? "stack overflow"
         : e == GL_STACK_UNDERFLOW ? "stack underflow" : e == GL_OUT_OF_MEMORY ? "out of memory"
         : e == 0x0506 ? "invalid framebuffer operation" : "unknown error";
}

static const char *gld_type_name(GLenum t) {
    switch (t) {
    case 0x824C: return "error";
    case 0x824D: return "deprecated";
    case 0x824E: return "undefined behaviour";
    case 0x824F: return "portability";
    case 0x8250: return "performance";
    case 0x8268: return "marker";
    default:     return "other";
    }
}

static void APIENTRY gld_message(GLenum source, GLenum type, GLuint id, GLenum severity, GLsizei length,
                                 const char *message, const void *user) {
    (void)source; (void)length; (void)user;
    if (g_gld < 2 && type != GLD_TYPE_ERROR && severity == GLD_SEVERITY_NOTIFICATION) return;
    if (type == 0x8269 || type == 0x826A) return;   /* push/pop group */
    /* each message at most 5 times (one in a frame would otherwise fill the log) */
    int k = 0;
    while (k < g_gld_seen_n && (g_gld_seen[k].id != id || g_gld_seen[k].type != type)) k++;
    if (k == g_gld_seen_n && k < (int)(sizeof g_gld_seen / sizeof g_gld_seen[0])) {
        g_gld_seen[k].id = id;
        g_gld_seen[k].type = type;
        g_gld_seen[k].n = 0;
        g_gld_seen_n++;
    }
    if (k < g_gld_seen_n && ++g_gld_seen[k].n > 5) {
        if (g_gld_seen[k].n == 6) log_warn("gldebug: (%s %u: no more of it is logged)", gld_type_name(type), (unsigned)id);
        return;
    }
    log_warn("gldebug: %s %u (since %s): %s", gld_type_name(type), (unsigned)id, g_gld_stage, message ? message : "");
}

/* every error pending now, against the stage that has just ended */
static int gld_drain(const char *stage) {
    int n = 0;
    /* the banner vanilla's checkGLError prints too, so an error this drains before "Pre render" reads it is still
     * seen in the same form - with the stretch of the start-up or the frame it was raised in */
    for (GLenum e; n < 16 && (e = glGetError()) != GL_NO_ERROR; n++) {
        log_warn("########## GL ERROR ##########");
        log_warn("@ %s", stage);
        log_warn("%u: %s", (unsigned)e, gld_error_name(e));
        log_warn("gldebug: GL error %u (%s) pending at the end of %s (raised since %s)", (unsigned)e,
                 gld_error_name(e), stage, g_gld_stage);
    }
    g_gld_stage = stage;
    return n;
}

void gl_debug_init(void) {
    if (!gl_debug_on()) return;
    const GlCaps *caps = gl_caps();
    const char *ver = (const char *)glGetString(GL_VERSION), *ren = (const char *)glGetString(GL_RENDERER);
    log_info("gldebug: GL_VERSION %s, GL_RENDERER %s", ver ? ver : "?", ren ? ren : "?");
    gld_drain("context creation");
    PFNGldCallback cb = NULL;
    PFNGldControl ctl = NULL;
    /* the version or the extension string decides, not the pointer: GLX hands out one for any name */
    int khr = caps->version >= 43 || gl_has_extension("GL_KHR_debug");
    if (khr) {
        cb = (PFNGldCallback)(uintptr_t)plat_gl_proc("glDebugMessageCallback");
        ctl = (PFNGldControl)(uintptr_t)plat_gl_proc("glDebugMessageControl");
    } else if (gl_has_extension("GL_ARB_debug_output")) {
        cb = (PFNGldCallback)(uintptr_t)plat_gl_proc("glDebugMessageCallbackARB");
        ctl = (PFNGldControl)(uintptr_t)plat_gl_proc("glDebugMessageControlARB");
    }
    if (!cb) {
        g_gld_checks = 1;
        log_info("gldebug: no KHR_debug or ARB_debug_output: GL errors are checked after each stage only");
        return;
    }
    cb(gld_message, NULL);
    if (ctl) ctl(GLD_DONT_CARE, GLD_DONT_CARE, GLD_DONT_CARE, 0, NULL, GL_TRUE);
    if (khr) glEnable(GLD_DEBUG_OUTPUT);     /* off by default in a context that is not a debug context */
    glEnable(GLD_DEBUG_OUTPUT_SYNCHRONOUS);  /* the message on the thread, and inside the call, that caused it */
    gld_drain("installing the debug callback");
    log_info("gldebug: debug messages through %s%s", khr ? "KHR_debug" : "ARB_debug_output",
             g_gld_checks ? ", and glGetError after each stage" : "");
}

int gl_debug_check(const char *stage) {
    if (!gl_debug_on()) return 0;
    if (!g_gld_checks) { g_gld_stage = stage; return 0; }   /* SC_GLDEBUG=1: the callback names the call */
    return gld_drain(stage);
}

void gl_debug_report(const char *where, unsigned first) {
    if (!gl_debug_on()) return;
    if (first)
        log_warn("gldebug: GL error %u (%s) at the check \"%s\" (raised since %s)", first, gld_error_name((GLenum)first),
                 where, g_gld_stage);
    gld_drain(where);   /* the rest: vanilla's check reads one error a frame */
}

/* ---- SC_GPUTIME: GPU time stamps */
#define GPT_FRAMES 4                 /* frames in flight before a frame's queries are read */
#define GPT_MARKS 24
#define GPT_TIMESTAMP 0x8E28
#define GPT_QUERY_RESULT 0x8866
#define GPT_QUERY_RESULT_AVAILABLE 0x8867
typedef void (APIENTRY *PFNGenQueries)(GLsizei, GLuint *);
typedef void (APIENTRY *PFNQueryCounter)(GLuint, GLenum);
typedef void (APIENTRY *PFNGetQueryObjectiv)(GLuint, GLenum, GLint *);
typedef void (APIENTRY *PFNGetQueryObjectui64v)(GLuint, GLenum, unsigned long long *);
static int g_gpt = -1, g_gpt_cpu_only;   /* g_gpt_cpu_only: SC_GPUTIME=cpu, the "cputime:" line alone */
static PFNGenQueries p_gen_queries;
static PFNQueryCounter p_query_counter;
static PFNGetQueryObjectiv p_get_query_iv;
static PFNGetQueryObjectui64v p_get_query_u64;
static GLuint g_gpt_q[GPT_FRAMES][GPT_MARKS];
static const char *g_gpt_label[GPT_FRAMES][GPT_MARKS];
static int g_gpt_n[GPT_FRAMES], g_gpt_frame;
static const char *g_gpt_names[GPT_MARKS];
static double g_gpt_sum[GPT_MARKS], g_gpt_total, g_gpt_t0;
static int g_gpt_names_n, g_gpt_frames;
static unsigned long long g_gpt_last_end;
static double g_gpt_between;
static int g_gpt_between_n;
/* the drawing thread's own CPU time over the same stretches (its cycle clock, which another process taking the core
 * does not advance), plus "pre" - from the last frame's swap to the first mark: input, ticks, the lightmap - and
 * "swap", the buffer swap itself; the stretches add up to the whole of the thread's frame */
static double g_cpt_sum[GPT_MARKS + 2], g_cpt_last, g_cpt_total;
static int g_cpt_frames;
static const char *g_cpt_names[GPT_MARKS + 2];
static int g_cpt_names_n;

/* net_thread_cpu_seconds' clock (net_socket.c), kept here so that the tests linking this file need no network layer */
static double cpt_now(void) {
#if defined(_WIN32) && (defined(__x86_64__) || defined(_M_X64))
    static double t0, rate;
    static unsigned long long c0;
    ULONG64 cyc = 0;
    QueryThreadCycleTime(GetCurrentThread(), &cyc);
    unsigned long long tsc = __rdtsc();
    double now = plat_time();
    if (t0 == 0.0) { t0 = now; c0 = tsc; }
    if (now - t0 > 0.5) rate = (double)(tsc - c0) / (now - t0);
    return rate > 0 ? (double)cyc / rate : (double)cyc / 3.0e9;
#elif defined(_WIN32)
    FILETIME created, exited, kernel, user;
    if (!GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user)) return 0.0;
    ULARGE_INTEGER k, u;
    k.LowPart = kernel.dwLowDateTime; k.HighPart = kernel.dwHighDateTime;
    u.LowPart = user.dwLowDateTime; u.HighPart = user.dwHighDateTime;
    return (double)(k.QuadPart + u.QuadPart) * 1e-7;
#else
    struct timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
#endif
}

static void cpt_add(const char *label) {
    double now = cpt_now();
    if (g_cpt_last > 0.0) {
        int k = 0;
        while (k < g_cpt_names_n && strcmp(g_cpt_names[k], label)) k++;
        if (k == g_cpt_names_n && k < GPT_MARKS + 2) g_cpt_names[g_cpt_names_n++] = label;
        if (k < GPT_MARKS + 2) g_cpt_sum[k] += now - g_cpt_last;
        g_cpt_total += now - g_cpt_last;
    }
    g_cpt_last = now;
}

static int gpt_on(void) {
    if (g_gpt >= 0) return g_gpt;
    g_gpt = 0;
    const char *e = getenv("SC_GPUTIME");
    if (!e) return 0;
    if (!strcmp(e, "cpu")) {   /* no time stamps: on the test GPU's driver they cost the drawing thread ~0.2 ms */
        g_gpt_cpu_only = 1;
        g_gpt = 1;
        return 1;
    }
    if (!gl_caps()->timer_query) {   /* the version or the extension string, not a (GLX: always non-NULL) pointer */
        log_warn("SC_GPUTIME: the driver has no timer queries (ARB_timer_query)");
        return 0;
    }
    p_gen_queries = (PFNGenQueries)(uintptr_t)plat_gl_proc("glGenQueries");
    p_query_counter = (PFNQueryCounter)(uintptr_t)plat_gl_proc("glQueryCounter");
    p_get_query_iv = (PFNGetQueryObjectiv)(uintptr_t)plat_gl_proc("glGetQueryObjectiv");
    p_get_query_u64 = (PFNGetQueryObjectui64v)(uintptr_t)plat_gl_proc("glGetQueryObjectui64v");
    if (!p_gen_queries || !p_query_counter || !p_get_query_iv || !p_get_query_u64) {
        log_warn("SC_GPUTIME: the driver has no timer queries (ARB_timer_query)");
        return 0;
    }
    for (int f = 0; f < GPT_FRAMES; f++) p_gen_queries(GPT_MARKS, g_gpt_q[f]);
    g_gpt = 1;
    return 1;
}

void gpt_mark(const char *label) {
    if (g_gld && gl_debug_on()) gl_debug_check(label);   /* SC_GLDEBUG: the frame's stretches are its stages */
    if (!gpt_on()) return;
    int f = g_gpt_frame % GPT_FRAMES, n = g_gpt_n[f];
    if (n >= GPT_MARKS) return;
    cpt_add(n == 0 ? "pre" : label);
    if (!g_gpt_cpu_only) p_query_counter(g_gpt_q[f][n], GPT_TIMESTAMP);
    g_gpt_label[f][n] = label;
    g_gpt_n[f] = n + 1;
}

void gpt_frame_end(void) {
    if (!gpt_on()) return;
    cpt_add("swap");
    g_cpt_frames++;
    {   /* the GPU's "swap" stretch: the buffer swap's own commands, from the last mark to just after it */
        int f0 = g_gpt_frame % GPT_FRAMES, n0 = g_gpt_n[f0];
        if (n0 > 0 && n0 < GPT_MARKS && !g_gpt_cpu_only) {
            p_query_counter(g_gpt_q[f0][n0], GPT_TIMESTAMP);
            g_gpt_label[f0][n0] = "swap";
            g_gpt_n[f0] = n0 + 1;
        }
    }
    g_gpt_frame++;
    int f = g_gpt_frame % GPT_FRAMES;   /* the oldest frame in the ring: read it, then reuse it */
    int n = g_gpt_n[f];
    if (n >= 2 && !g_gpt_cpu_only) {
        GLint ok = 0;
        p_get_query_iv(g_gpt_q[f][n - 1], GPT_QUERY_RESULT_AVAILABLE, &ok);
        if (!ok) g_gpt_last_end = 0;
        if (ok) {
            unsigned long long t[GPT_MARKS];
            for (int i = 0; i < n; i++) p_get_query_u64(g_gpt_q[f][i], GPT_QUERY_RESULT, &t[i]);
            for (int i = 1; i < n; i++) {
                const char *l = g_gpt_label[f][i];
                int k = 0;
                while (k < g_gpt_names_n && strcmp(g_gpt_names[k], l)) k++;
                if (k == g_gpt_names_n && k < GPT_MARKS) g_gpt_names[g_gpt_names_n++] = l;
                if (k < GPT_MARKS) g_gpt_sum[k] += (double)(t[i] - t[i - 1]) * 1e-6;
            }
            g_gpt_total += (double)(t[n - 1] - t[0]) * 1e-6;
            /* "between": from the last mark of the frame before to the first of this one - the swap and the next
             * frame's start, busy or idle (a timestamp says when the GPU got there, not what it did meanwhile) */
            if (g_gpt_last_end && t[0] > g_gpt_last_end) { g_gpt_between += (double)(t[0] - g_gpt_last_end) * 1e-6; g_gpt_between_n++; }
            g_gpt_last_end = t[n - 1];
            g_gpt_frames++;
        }
    }
    g_gpt_n[f] = 0;
    double now = plat_time();
    if (g_gpt_t0 == 0.0) g_gpt_t0 = now;
    if (now - g_gpt_t0 >= 1.0 && (g_gpt_frames > 0 || (g_gpt_cpu_only && g_cpt_frames > 0))) {
        char line[1024];
        int o;
        if (g_gpt_frames > 0) {
            o = snprintf(line, sizeof line, "gputime: %d frames, total %.3f ms/frame |", g_gpt_frames, g_gpt_total / g_gpt_frames);
            for (int k = 0; k < g_gpt_names_n && o < (int)sizeof line - 40; k++) {
                o += snprintf(line + o, sizeof line - (size_t)o, " %s %.3f", g_gpt_names[k], g_gpt_sum[k] / g_gpt_frames);
                g_gpt_sum[k] = 0.0;
            }
            if (g_gpt_between_n && o < (int)sizeof line - 40)
                o += snprintf(line + o, sizeof line - (size_t)o, " | between %.3f", g_gpt_between / g_gpt_between_n);
            log_info("%s", line);
        }
        g_gpt_between = 0.0;
        g_gpt_between_n = 0;
        if (g_cpt_frames > 0) {
            o = snprintf(line, sizeof line, "cputime: %d frames, total %.3f ms/frame |", g_cpt_frames,
                         g_cpt_total * 1e3 / g_cpt_frames);
            for (int k = 0; k < g_cpt_names_n && o < (int)sizeof line - 40; k++) {
                o += snprintf(line + o, sizeof line - (size_t)o, " %s %.3f", g_cpt_names[k], g_cpt_sum[k] * 1e3 / g_cpt_frames);
                g_cpt_sum[k] = 0.0;
            }
            log_info("%s", line);
        }
        g_cpt_total = 0.0;
        g_cpt_frames = 0;
        g_gpt_total = 0.0;
        g_gpt_frames = 0;
        g_gpt_t0 = now;
    }
}
