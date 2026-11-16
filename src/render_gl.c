/* render_gl.c - immediate mode collected into arrays (see render_gl.h). */
#include "render_gl.h"
#include "util.h"
#include "platform.h"
#include "render_shader.h"   /* gl_caps: timer queries only where the GL has them */
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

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
static int g_gpt = -1;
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

static int gpt_on(void) {
    if (g_gpt >= 0) return g_gpt;
    g_gpt = 0;
    if (!getenv("SC_GPUTIME")) return 0;
    if (!gl_caps()->timer_query) {   /* the version or the extension string, not a (GLX: always non-NULL) pointer */
        log_warn("SC_GPUTIME: the driver has no timer queries (ARB_timer_query)");
        return 0;
    }
    p_gen_queries = (PFNGenQueries)plat_gl_proc("glGenQueries");
    p_query_counter = (PFNQueryCounter)plat_gl_proc("glQueryCounter");
    p_get_query_iv = (PFNGetQueryObjectiv)plat_gl_proc("glGetQueryObjectiv");
    p_get_query_u64 = (PFNGetQueryObjectui64v)plat_gl_proc("glGetQueryObjectui64v");
    if (!p_gen_queries || !p_query_counter || !p_get_query_iv || !p_get_query_u64) {
        log_warn("SC_GPUTIME: the driver has no timer queries (ARB_timer_query)");
        return 0;
    }
    for (int f = 0; f < GPT_FRAMES; f++) p_gen_queries(GPT_MARKS, g_gpt_q[f]);
    g_gpt = 1;
    return 1;
}

void gpt_mark(const char *label) {
    if (!gpt_on()) return;
    int f = g_gpt_frame % GPT_FRAMES, n = g_gpt_n[f];
    if (n >= GPT_MARKS) return;
    p_query_counter(g_gpt_q[f][n], GPT_TIMESTAMP);
    g_gpt_label[f][n] = label;
    g_gpt_n[f] = n + 1;
}

void gpt_frame_end(void) {
    if (!gpt_on()) return;
    g_gpt_frame++;
    int f = g_gpt_frame % GPT_FRAMES;   /* the oldest frame in the ring: read it, then reuse it */
    int n = g_gpt_n[f];
    if (n >= 2) {
        GLint ok = 0;
        p_get_query_iv(g_gpt_q[f][n - 1], GPT_QUERY_RESULT_AVAILABLE, &ok);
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
            g_gpt_frames++;
        }
    }
    g_gpt_n[f] = 0;
    double now = plat_time();
    if (g_gpt_t0 == 0.0) g_gpt_t0 = now;
    if (now - g_gpt_t0 >= 1.0 && g_gpt_frames > 0) {
        char line[1024];
        int o = snprintf(line, sizeof line, "gputime: %d frames, total %.3f ms/frame |", g_gpt_frames, g_gpt_total / g_gpt_frames);
        for (int k = 0; k < g_gpt_names_n && o < (int)sizeof line - 40; k++) {
            o += snprintf(line + o, sizeof line - (size_t)o, " %s %.3f", g_gpt_names[k], g_gpt_sum[k] / g_gpt_frames);
            g_gpt_sum[k] = 0.0;
        }
        log_info("%s", line);
        g_gpt_total = 0.0;
        g_gpt_frames = 0;
        g_gpt_t0 = now;
    }
}
