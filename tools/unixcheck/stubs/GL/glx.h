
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
