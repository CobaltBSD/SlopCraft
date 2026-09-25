/* gl_egl.c - a real OpenGL with no window system: EGL off to one side, drawing into a buffer this file then
 * hands back. The other implementation of src/gl_fb.h, and the one a build prefers.
 *
 * Why this exists. The terminal front end needs a picture and has nowhere to put it: no X server, no Wayland
 * compositor, no console it may mode-set. src/gl_soft.c answers that by rasterising the fixed-function GL 1.1
 * the client draws through, by hand, in about fifteen hundred lines. That is a lot of GL to reimplement, and it
 * is GL only as far as this one client exercises it. But Mesa already ships a conformant software GL -
 * llvmpipe, and softpipe behind it - and EGL is the way to ask for a context without a surface to put it on.
 * So wherever Mesa is installed, which on Linux and the BSDs is very nearly everywhere, the terminal front end
 * should be running a real driver rather than this tree's own rasteriser, and get the whole of GL rather than
 * the subset gl_soft.c models: the texture environment it does not implement, mipmaps, vertex buffer objects,
 * and the rest. It is also faster, because llvmpipe is threaded and vectorised and gl_soft.c is neither.
 *
 * Nothing about it is terminal specific: this is an offscreen GL, and src/platform_tty.c is simply the front
 * end that wants one. eglBindAPI(EGL_OPENGL_API) asks for DESKTOP GL rather than GLES, exactly as the DRM front
 * end's hardware path does, because the client is fixed-function and GLES has no fixed function.
 *
 * Where the pixels live. Two ways, tried in this order:
 *
 *   pbuffer      an ordinary offscreen EGL surface of the size the front end asked for. The default framebuffer
 *                is then real, glReadPixels reads the back buffer, and there is nothing else to arrange. Not
 *                every driver offers a pbuffer config on the surfaceless platform, hence the second way.
 *   surfaceless  eglMakeCurrent with EGL_NO_SURFACE (EGL_KHR_surfaceless_context), and a framebuffer object
 *                built here - a texture for the colour, a renderbuffer for the depth - left bound for the life
 *                of the process. The client never touches GL_FRAMEBUFFER itself, so nothing can unbind it, and
 *                the entry points come through eglGetProcAddress like every other extension in this tree.
 *
 * The frame comes back with glReadPixels, once a frame, when the front end presents: GL_RGBA bytes with row 0
 * at the bottom, which is the layout src/gl_fb.h promises and what the framebuffer has anyway. That is a copy
 * per frame of a picture that is at most a few hundred kilobytes; against a software driver it does not show.
 *
 * Failures are fatal and say so. A build that linked EGL has no rasteriser in it to fall back to - gl_soft.c
 * and libGL define the same symbols, so a binary links one or the other - so if EGL cannot produce a desktop GL
 * context on this machine there is nothing to do but say which step failed and how to build the other one.
 */

#include "gl_fb.h"
#include "util.h"

#include <EGL/egl.h>
#include <GL/gl.h>

#include <stdlib.h>
#include <string.h>

/* EGL_EXT_platform_base and EGL_MESA_platform_surfaceless; an EGL 1.4 header predates both. */
#ifndef EGL_PLATFORM_SURFACELESS_MESA
#define EGL_PLATFORM_SURFACELESS_MESA 0x31DD
#endif
#ifndef EGL_PBUFFER_BIT
#define EGL_PBUFFER_BIT 0x0001
#endif
#ifndef EGL_WIDTH
#define EGL_WIDTH  0x3057
#define EGL_HEIGHT 0x3056
#endif

/* GL_ARB_framebuffer_object, which a GL 1.1 <GL/gl.h> does not declare. Resolved through eglGetProcAddress. */
#ifndef GL_FRAMEBUFFER
#define GL_FRAMEBUFFER          0x8D40
#define GL_RENDERBUFFER         0x8D41
#define GL_COLOR_ATTACHMENT0    0x8CE0
#define GL_DEPTH_ATTACHMENT     0x8D00
#define GL_FRAMEBUFFER_COMPLETE 0x8CD5
#endif
#ifndef GL_DEPTH_COMPONENT16
#define GL_DEPTH_COMPONENT16 0x81A5
#endif
#ifndef GL_DEPTH_COMPONENT24
#define GL_DEPTH_COMPONENT24 0x81A6
#endif

typedef void (APIENTRY *PFNGenFramebuffers)(GLsizei, GLuint *);
typedef void (APIENTRY *PFNBindFramebuffer)(GLenum, GLuint);
typedef void (APIENTRY *PFNFramebufferTexture2D)(GLenum, GLenum, GLenum, GLuint, GLint);
typedef void (APIENTRY *PFNGenRenderbuffers)(GLsizei, GLuint *);
typedef void (APIENTRY *PFNBindRenderbuffer)(GLenum, GLuint);
typedef void (APIENTRY *PFNRenderbufferStorage)(GLenum, GLenum, GLsizei, GLsizei);
typedef void (APIENTRY *PFNFramebufferRenderbuffer)(GLenum, GLenum, GLenum, GLuint);
typedef GLenum (APIENTRY *PFNCheckFramebufferStatus)(GLenum);

static struct {
    EGLDisplay dpy;
    EGLContext ctx;
    EGLSurface surf;
    EGLConfig cfg;
    int w, h;
    uint8_t *px;
    int fbo_path;               /* 1 when the frame goes into a framebuffer object, 0 for a pbuffer */
    GLuint fbo, tex, depth;
    PFNGenFramebuffers gen_fb;
    PFNBindFramebuffer bind_fb;
    PFNFramebufferTexture2D fb_tex;
    PFNGenRenderbuffers gen_rb;
    PFNBindRenderbuffer bind_rb;
    PFNRenderbufferStorage rb_store;
    PFNFramebufferRenderbuffer fb_rb;
    PFNCheckFramebufferStatus fb_status;
} E = { EGL_NO_DISPLAY, EGL_NO_CONTEXT, EGL_NO_SURFACE, (EGLConfig)0, 0, 0, NULL, 0, 0, 0, 0,
        NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL };

static void *egl_proc(const char *name) {
    return (void *)(uintptr_t)eglGetProcAddress(name);
}

/* The surfaceless platform first - no device node, no display server, no /dev/dri needed for llvmpipe - and
 * eglGetDisplay(EGL_DEFAULT_DISPLAY) after it, which is what an EGL without that extension answers to and what
 * picks up a DISPLAY or WAYLAND_DISPLAY when one happens to be there. */
static const char *egl_open_display(void) {
    EGLDisplay (*get_platform_display)(EGLenum, void *, const EGLint *) =
        (EGLDisplay (*)(EGLenum, void *, const EGLint *))(uintptr_t)egl_proc("eglGetPlatformDisplayEXT");
    EGLint major = 0, minor = 0;
    if (get_platform_display) {
        E.dpy = get_platform_display(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
        if (E.dpy != EGL_NO_DISPLAY && eglInitialize(E.dpy, &major, &minor)) return "surfaceless";
        E.dpy = EGL_NO_DISPLAY;
    }
    E.dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (E.dpy != EGL_NO_DISPLAY && eglInitialize(E.dpy, &major, &minor)) return "default display";
    E.dpy = EGL_NO_DISPLAY;
    return NULL;
}

/* A config that can carry a desktop GL context. A pbuffer one is asked for first because a pbuffer needs no
 * extension to read back from; without one the framebuffer object path takes over and the surface type stops
 * mattering. */
static int egl_config_try(EGLint surface_type, EGLint depth) {
    EGLint attrs[] = {
        EGL_SURFACE_TYPE,    surface_type,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
        EGL_RED_SIZE,        8,
        EGL_GREEN_SIZE,      8,
        EGL_BLUE_SIZE,       8,
        EGL_ALPHA_SIZE,      8,
        EGL_DEPTH_SIZE,      depth,
        EGL_NONE
    };
    EGLint n = 0;
    return eglChooseConfig(E.dpy, attrs, &E.cfg, 1, &n) && n > 0;
}

/* 24 bits of depth first and 16 after it: 16 is the GL minimum and is always offered, but the client draws a
 * whole world and z-fights at 16. */
static int egl_choose_config(int *pbuffer) {
    *pbuffer = 1;
    if (egl_config_try(EGL_PBUFFER_BIT, 24) || egl_config_try(EGL_PBUFFER_BIT, 16)) return 1;
    *pbuffer = 0;                                   /* no surface type asked for: a surfaceless context will do */
    return egl_config_try(0, 24) || egl_config_try(0, 16);
}

static void egl_resolve_fbo(void) {
    E.gen_fb    = (PFNGenFramebuffers)(uintptr_t)egl_proc("glGenFramebuffers");
    E.bind_fb   = (PFNBindFramebuffer)(uintptr_t)egl_proc("glBindFramebuffer");
    E.fb_tex    = (PFNFramebufferTexture2D)(uintptr_t)egl_proc("glFramebufferTexture2D");
    E.gen_rb    = (PFNGenRenderbuffers)(uintptr_t)egl_proc("glGenRenderbuffers");
    E.bind_rb   = (PFNBindRenderbuffer)(uintptr_t)egl_proc("glBindRenderbuffer");
    E.rb_store  = (PFNRenderbufferStorage)(uintptr_t)egl_proc("glRenderbufferStorage");
    E.fb_rb     = (PFNFramebufferRenderbuffer)(uintptr_t)egl_proc("glFramebufferRenderbuffer");
    E.fb_status = (PFNCheckFramebufferStatus)(uintptr_t)egl_proc("glCheckFramebufferStatus");
    if (E.gen_fb && E.bind_fb && E.fb_tex && E.gen_rb && E.bind_rb && E.rb_store && E.fb_rb && E.fb_status)
        return;
    fatal("gl: this EGL has no desktop OpenGL context with framebuffer objects, and offered no pbuffer config\n"
          "  either, so there is nowhere to draw. Build the software rasteriser instead: TTY_GL=soft make tty");
}

/* (Re)sizes whichever of the two targets this context has. */
static void egl_size_target(void) {
    if (!E.fbo_path) {
        EGLint attrs[] = { EGL_WIDTH, 0, EGL_HEIGHT, 0, EGL_NONE };
        attrs[1] = E.w;
        attrs[3] = E.h;
        if (E.surf != EGL_NO_SURFACE) {
            eglMakeCurrent(E.dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            eglDestroySurface(E.dpy, E.surf);
            E.surf = EGL_NO_SURFACE;
        }
        E.surf = eglCreatePbufferSurface(E.dpy, E.cfg, attrs);
        if (E.surf == EGL_NO_SURFACE) fatal("gl: eglCreatePbufferSurface(%dx%d) failed", E.w, E.h);
        if (!eglMakeCurrent(E.dpy, E.surf, E.surf, E.ctx)) fatal("gl: eglMakeCurrent on the pbuffer failed");
        return;
    }
    if (!E.fbo) {
        E.gen_fb(1, &E.fbo);
        glGenTextures(1, &E.tex);
        E.gen_rb(1, &E.depth);
    }
    glBindTexture(GL_TEXTURE_2D, E.tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, E.w, E.h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glBindTexture(GL_TEXTURE_2D, 0);
    E.bind_fb(GL_FRAMEBUFFER, E.fbo);
    E.fb_tex(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, E.tex, 0);
    /* 24 bits of depth, and 16 - the GL minimum - if the driver will not give 24. */
    E.bind_rb(GL_RENDERBUFFER, E.depth);
    E.rb_store(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, E.w, E.h);
    E.bind_rb(GL_RENDERBUFFER, 0);
    E.fb_rb(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, E.depth);
    if (E.fb_status(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        E.bind_rb(GL_RENDERBUFFER, E.depth);
        E.rb_store(GL_RENDERBUFFER, GL_DEPTH_COMPONENT16, E.w, E.h);
        E.bind_rb(GL_RENDERBUFFER, 0);
        if (E.fb_status(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
            fatal("gl: the %dx%d framebuffer object is not complete", E.w, E.h);
        log_warn("gl: no 24-bit depth renderbuffer; using 16, which z-fights at a distance");
    }
}

static void egl_init(void) {
    const char *how = egl_open_display();
    const char *vendor;
    int pbuffer = 0;
    if (!how)
        fatal("gl: no EGL display. This build renders through EGL and has no software rasteriser in it;\n"
              "  install Mesa (apt install libegl-mesa0 libgl1-mesa-dri), or build the rasteriser with\n"
              "  TTY_GL=soft make tty");
    if (!eglBindAPI(EGL_OPENGL_API))
        fatal("gl: this EGL has no desktop OpenGL (eglBindAPI(EGL_OPENGL_API) failed). The client is\n"
              "  fixed-function GL 1.1 and GLES has no fixed function, so GLES is no use here. Install a Mesa\n"
              "  with desktop GL, or build the software rasteriser with TTY_GL=soft make tty");
    if (!egl_choose_config(&pbuffer)) fatal("gl: no EGL config offers a desktop OpenGL context");
    E.ctx = eglCreateContext(E.dpy, E.cfg, EGL_NO_CONTEXT, NULL);
    if (E.ctx == EGL_NO_CONTEXT) fatal("gl: eglCreateContext for desktop OpenGL failed");
    E.fbo_path = !pbuffer;
    if (E.fbo_path) {
        if (!eglMakeCurrent(E.dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, E.ctx))
            fatal("gl: no pbuffer config and no surfaceless context either (EGL_KHR_surfaceless_context);\n"
                  "  build the software rasteriser with TTY_GL=soft make tty");
        egl_resolve_fbo();
    }
    vendor = eglQueryString(E.dpy, EGL_VENDOR);
    log_info("gl: EGL on the %s, desktop GL context, %s, drawing into %s", how,
             vendor ? vendor : "unknown vendor", E.fbo_path ? "a framebuffer object" : "a pbuffer");
}

void glfb_resize(int w, int h) {
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    if (E.dpy == EGL_NO_DISPLAY) egl_init();
    if (w == E.w && h == E.h && E.px) return;
    E.w = w;
    E.h = h;
    egl_size_target();
    free(E.px);
    E.px = (uint8_t *)xmalloc((size_t)E.w * (size_t)E.h * 4);
    memset(E.px, 0, (size_t)E.w * (size_t)E.h * 4);
    log_info("gl: %dx%d", E.w, E.h);
}

const uint8_t *glfb_pixels(int *w, int *h) {
    if (w) *w = E.w;
    if (h) *h = E.h;
    if (!E.px) return NULL;
    glFinish();
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, E.w, E.h, GL_RGBA, GL_UNSIGNED_BYTE, E.px);
    return E.px;
}

void *glfb_proc(const char *name) { return egl_proc(name); }
