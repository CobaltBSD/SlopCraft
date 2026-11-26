/* render_gl.h - the GL fast paths: what the renderer does with the GL the driver offers beyond what OpenGL 1.1
 * immediate mode needs, each resolved at run time with the 1.1 path kept behind it, each switchable (glx_*).
 *
 * rb_*: glBegin/glEnd with the vertices collected into one array and submitted by a single glDrawArrays.
 *
 * Vanilla 1.12.2 draws nearly everything that is not a chunk or a model part through Tessellator/BufferBuilder:
 * the vertices of a whole batch (every particle of a layer, a run of glyphs, a weather column set) go into one
 * buffer and reach GL in one draw call. The C client was written against OpenGL 1.1's immediate mode instead, so
 * the same batch costs a glColor, a glTexCoord and a glVertex call per vertex - a few hundred thousand calls a frame
 * in a busy scene, each a trip through the driver. rb_* is BufferBuilder's shape behind immediate mode's names:
 *
 *     rb_begin(GL_QUADS);                 glBegin(GL_QUADS);
 *     rb_color4f(r, g, b, a);             glColor4f(r, g, b, a);
 *     rb_texcoord2f(u, v);                glTexCoord2f(u, v);
 *     rb_vertex3f(x, y, z);               glVertex3f(x, y, z);
 *     rb_end();                           glEnd();
 *
 * The vertices, their attributes and their order are exactly those immediate mode would have submitted, so the
 * picture is the same (glDrawArrays is defined as the sequence of glArrayElement calls between glBegin and glEnd,
 * which is defined as the attribute and vertex calls themselves). Colours are kept as floats, as glColor4f passes
 * them. Only the attributes the batch actually sets become arrays; the others keep GL's current value, as they do
 * in immediate mode. After rb_end the current colour, texture coordinate and normal are what the last call inside
 * the batch set - immediate mode's side effect, which drawing from arrays leaves undefined - so code after the
 * batch that relies on "the colour is still the last glColor" keeps working.
 *
 * Outside an open batch the setters are the GL calls themselves. The batch is drawn from client memory, which is
 * OpenGL 1.1 (glVertexPointer, glDrawArrays), so every driver has it, the software rasteriser included.
 *
 * Main thread only (GL). One batch is open at a time: rb_begin inside an open batch draws the open one first. */
#ifndef SC_RENDER_GL_H
#define SC_RENDER_GL_H

#include "gl_include.h"   /* <GL/gl.h>, without <windows.h> */
#include <stdint.h>

typedef struct RbVertex { float x, y, z, u, v, r, g, b, a, nx, ny, nz; } RbVertex;

enum { RB_COLOR = 1, RB_TEX = 2, RB_NORMAL = 4 };

typedef struct RbState {
    RbVertex cur;        /* the attributes the next vertex takes (x, y, z unused) */
    RbVertex *v;
    int n, cap;
    int open;            /* between rb_begin and rb_end */
    unsigned used;       /* RB_* set inside the open batch */
    GLenum mode;
} RbState;

extern RbState g_rb;

void rb_begin(GLenum mode);
void rb_end(void);
void rb_grow_(void);
void rb_first_(unsigned attr);   /* the batch's first call of one attribute (back-fills earlier vertices) */

static inline void rb_color4f(float r, float g, float b, float a) {
    if (!g_rb.open) { glColor4f(r, g, b, a); return; }
    if (!(g_rb.used & RB_COLOR)) rb_first_(RB_COLOR);
    g_rb.cur.r = r; g_rb.cur.g = g; g_rb.cur.b = b; g_rb.cur.a = a;
}
static inline void rb_color3f(float r, float g, float b) { rb_color4f(r, g, b, 1.0f); }
/* glColor4ub: GL turns each byte into c / 255 */
static inline void rb_color4ub(GLubyte r, GLubyte g, GLubyte b, GLubyte a) {
    if (!g_rb.open) { glColor4ub(r, g, b, a); return; }
    rb_color4f((float)r / 255.0f, (float)g / 255.0f, (float)b / 255.0f, (float)a / 255.0f);
}
static inline void rb_texcoord2f(float u, float v) {
    if (!g_rb.open) { glTexCoord2f(u, v); return; }
    if (!(g_rb.used & RB_TEX)) rb_first_(RB_TEX);
    g_rb.cur.u = u; g_rb.cur.v = v;
}
/* glTexCoord2d: GL keeps texture coordinates as floats */
static inline void rb_texcoord2d(double u, double v) { rb_texcoord2f((float)u, (float)v); }
static inline void rb_normal3f(float x, float y, float z) {
    if (!g_rb.open) { glNormal3f(x, y, z); return; }
    if (!(g_rb.used & RB_NORMAL)) rb_first_(RB_NORMAL);
    g_rb.cur.nx = x; g_rb.cur.ny = y; g_rb.cur.nz = z;
}
static inline void rb_vertex3f(float x, float y, float z) {
    if (!g_rb.open) { glVertex3f(x, y, z); return; }   /* SC_NO_GLBATCH: inside a real glBegin */
    if (g_rb.n == g_rb.cap) rb_grow_();
    RbVertex *p = &g_rb.v[g_rb.n++];
    *p = g_rb.cur;
    p->x = x; p->y = y; p->z = z;
}
static inline void rb_vertex2f(float x, float y) { rb_vertex3f(x, y, 0.0f); }

/* Whether rb_begin batches ("batch" below); off, rb_begin/rb_end are glBegin/glEnd and the setters plain GL calls. */
int rb_enabled(void);

/* Run-time switches for the GL fast paths, so that each can be measured and pixel-compared against the path it
 * replaces. Every fast path registers an int flag under a short name (1 = in use); SC_GLOFF=name,name,... at start
 * turns paths off, and the developer script op "glpath NAME 0|1" flips one mid-run - with "freeze 1" holding the
 * world still, one process then draws the same frame both ways for a pixel-by-pixel comparison. */
void glx_register(const char *name, int *flag);
int  glx_switch(const char *name, int on);   /* 0 when no path of that name has registered */

/* glClear(mask), its depth part as a quad. This driver spends some 30 microseconds of the calling thread in every
 * glClear that clears depth, whatever else it clears (half that for colour alone); a quad that covers the window and
 * writes depth 1.0 everywhere costs a quarter of it. The quad is drawn with the colour writes masked, the depth test
 * passing always and the depth range [1, 1], so that every pixel's depth becomes exactly the far value whatever the
 * quad's coordinates - which is what the clear writes (glClearDepth is 1.0 throughout); the rest of the mask is
 * glClear's. Only where the two are the same operation: depth writes on, the viewport the whole window, the window's
 * own framebuffer, no program, filled polygons, no stencil or alpha-to-coverage, polygon offset or stipple, no clip
 * plane, a face that is not culled; the alpha test, if on, is made to pass for the quad. Everything it changes is
 * put back. Otherwise, and with the "depthquad" switch off (SC_GLOFF=depthquad), it is glClear(mask). Windows only,
 * where it was measured. */
void glx_clear(GLbitfield mask);

/* SC_GPUTIME=1: GPU time stamps (ARB_timer_query, OpenGL 3.3) between the marks the frame passes, read back three
 * frames later so nothing waits on the GPU, and logged once a second as milliseconds of GPU time per frame for each
 * stretch ("gputime: total 4.10 | sky 0.21 terrain 2.80 ..."). The stretch ending at a mark carries that mark's
 * label. A machine whose CPU is shared makes frame rates noisy; GPU time is the part of the frame a pixel-path
 * change can move, and this measures it without a glFinish in the frame. A no-op without the variable.
 * Beside it, "cputime:" is the drawing thread's own CPU time over the same stretches, plus "pre" (the last swap to
 * the first mark: input, ticks, the lightmap) and "swap" (the buffer swap), so that its stretches add up to the
 * thread's whole frame. The GPU's line has a "swap" stretch too (a time stamp right after the swap) and, after the
 * bar, "between": from that stamp to the next frame's first mark. SC_GPUTIME=cpu logs the "cputime:" line alone and
 * makes no time stamps (no timer queries needed): on the test GPU's Windows driver the stamps themselves cost the
 * drawing thread some 0.2 ms a frame, which SC_GPUTIME=1's CPU stretches include. */
void gpt_mark(const char *label);   /* label: a string literal */
void gpt_frame_end(void);           /* once a frame, after the buffer swap */

/* SC_GLDEBUG=1 (development): which GL call the driver rejected, and in which stage of the start-up or the frame.
 * Vanilla's checkGLError ("@ Pre render", game.c) only says that some call since the last check raised an error.
 * With the variable set, gl_debug_init installs a debug message callback on the window's context (KHR_debug or
 * OpenGL 4.3, else ARB_debug_output, found by the version and the extension string; synchronous, so it runs inside
 * the offending call) that logs each error and warning the driver reports, with its own text - Mesa's names the
 * function and the argument it rejected - as "gldebug: error ID (since STAGE): MESSAGE", each message at most five
 * times. The stages are the start-up's (game.c, startup_mark), the frame's stretches (gpt_mark), a loading screen
 * frame and the Forge layer's raw GL. SC_GLDEBUG=2 also drains glGetError at the end of every stage
 * (gl_debug_check), logging each pending error against the stage it was raised in, and logs the driver's
 * notifications; a driver with neither extension gets those checks at SC_GLDEBUG=1 too. Vanilla's check itself
 * still logs as vanilla does, and then (gl_debug_report) the stage and the errors behind the one it read. Without
 * the variable all of it is a no-op and the GL sees no call more.
 * stage: a string literal (it is kept and named by later messages). gl_debug_check returns the errors it found. */
int  gl_debug_on(void);             /* 0, 1 or 2 */
void gl_debug_init(void);           /* once, right after the window's context is made current */
int  gl_debug_check(const char *stage);
void gl_debug_report(const char *where, unsigned first);   /* after vanilla's checkGLError read `first` (0: none) */

/* ---- UltraFPS: terrain through a GLSL program and a 16-byte vertex (render_terrain_glsl.c) */
typedef struct TerrainVertex16 {
    int16_t x, y, z;        /* 1/128 block, relative to the region's corner, y - 128 */
    uint8_t sky, blk;       /* lightmap coordinates, 0..240 */
    uint16_t u, v;          /* 1/65536 of the atlas */
    uint8_t r, g, b, a;
} TerrainVertex16;
/* once, with a GL context: 1 when ultrafps is set, the "terrainshader" path is on and the program linked */
int  tsh_init(int ultrafps);
int  tsh_active(void);
void tsh_begin(float alpha_ref);   /* glUseProgram with the current fog; alpha_ref < 0: no alpha test */
void tsh_pointers(void);    /* the attribute pointers into the bound GL_ARRAY_BUFFER, from offset 0 */
void tsh_end(void);
void tsh_pack(TerrainVertex16 *o, float x, float y, float z, float u, float v, const uint8_t rgba[4], float sky, float blk);

#endif
