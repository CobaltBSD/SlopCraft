
#ifndef STUB_GLX_H
#define STUB_GLX_H
#include <X11/Xlib.h>
#include <GL/gl.h>
typedef struct __GLXcontextRec *GLXContext;
typedef XID GLXDrawable;
#define GLX_USE_GL 1
#define GLX_BUFFER_SIZE 2
#define GLX_RGBA 4
#define GLX_DOUBLEBUFFER 5
#define GLX_STEREO 6
#define GLX_RED_SIZE 8
#define GLX_GREEN_SIZE 9
#define GLX_BLUE_SIZE 10
#define GLX_ALPHA_SIZE 11
#define GLX_DEPTH_SIZE 12
#define GLX_STENCIL_SIZE 13
/* GLX 1.3: framebuffer configs and pbuffers, which the headless front end renders into. */
typedef struct __GLXFBConfigRec *GLXFBConfig;
typedef XID GLXPbuffer;
#define GLX_X_RENDERABLE 0x8012
#define GLX_DRAWABLE_TYPE 0x8010
#define GLX_RENDER_TYPE 0x8011
#define GLX_X_VISUAL_TYPE 0x22
#define GLX_WINDOW_BIT 0x00000001
#define GLX_PIXMAP_BIT 0x00000002
#define GLX_PBUFFER_BIT 0x00000004
#define GLX_RGBA_BIT 0x00000001
#define GLX_RGBA_TYPE 0x8014
#define GLX_PBUFFER_WIDTH 0x8041
#define GLX_PBUFFER_HEIGHT 0x8040
#define GLX_LARGEST_PBUFFER 0x801C
#define GLX_PRESERVED_CONTENTS 0x801B
Bool glXQueryVersion(Display *d, int *major, int *minor);
GLXFBConfig *glXChooseFBConfig(Display *d, int screen, const int *attribs, int *nelements);
XVisualInfo *glXGetVisualFromFBConfig(Display *d, GLXFBConfig config);
GLXPbuffer glXCreatePbuffer(Display *d, GLXFBConfig config, const int *attribs);
void glXDestroyPbuffer(Display *d, GLXPbuffer pbuf);
GLXContext glXCreateNewContext(Display *d, GLXFBConfig config, int render_type, GLXContext share, Bool direct);
Bool glXMakeContextCurrent(Display *d, GLXDrawable draw, GLXDrawable read, GLXContext ctx);

XVisualInfo *glXChooseVisual(Display *d, int screen, int *attribs);
GLXContext glXCreateContext(Display *d, XVisualInfo *vi, GLXContext share, Bool direct);
void glXDestroyContext(Display *d, GLXContext ctx);
Bool glXMakeCurrent(Display *d, GLXDrawable draw, GLXContext ctx);
void glXSwapBuffers(Display *d, GLXDrawable draw);
Bool glXIsDirect(Display *d, GLXContext ctx);
int glXGetConfig(Display *d, XVisualInfo *vi, int attrib, int *value);
const char *glXQueryExtensionsString(Display *d, int screen);
void (*glXGetProcAddressARB(const unsigned char *name))(void);
#endif
