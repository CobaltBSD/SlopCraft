/* gl_fb.h - the contract between a front end that has no window system and the OpenGL behind it: a framebuffer
 * the front end presents itself, rather than a surface the display server owns. Two files implement it and a
 * binary links exactly one of them:
 *
 *   src/gl_egl.c    a REAL OpenGL through EGL with no window and no display server - the surfaceless platform
 *                   when Mesa offers it, a pbuffer otherwise - and glReadPixels to get the frame back. This is
 *                   what "make tty" builds wherever EGL is installed, which on Linux and the BSDs means
 *                   wherever Mesa is: llvmpipe then rasterises in software, but it is a conformant GL doing it.
 *   src/gl_soft.c   a software rasteriser implementing the fixed-function GL 1.1 the client draws through, with
 *                   no GL library involved at all. The fallback: Windows, where this tree has no Mesa and the
 *                   bundled toolchain has no EGL, and any Unix without EGL. Also the software path of the DRM
 *                   front end (-DSC_DRM_SOFT), which scans its framebuffer out on a dumb buffer.
 *
 * Which one a build took is in the build log and in the front end's start-up log. Used by src/platform_tty.c
 * and by src/platform_drm.c's software path.
 */
#ifndef SC_GL_FB_H
#define SC_GL_FB_H

#include <stdint.h>

/* The colour buffer: width * height RGBA bytes, row 0 at the BOTTOM as OpenGL has it. Valid until the next
 * glfb_resize. Never NULL once glfb_resize has been called with a positive size and the GL came up. Under
 * src/gl_egl.c this is where the frame is read back, so call it once a frame, after drawing. */
const uint8_t *glfb_pixels(int *w, int *h);

/* (Re)allocates the colour and depth buffers, bringing the GL up on the first call. The viewport is not touched
 * - the client sets that itself from the size the platform layer reports. Called by the platform backend at
 * start-up and on a resize. */
void glfb_resize(int w, int h);

/* plat_gl_proc for this GL. src/gl_egl.c forwards to eglGetProcAddress, so the client's run-time-resolved
 * extensions (vertex buffer objects above all) are really there; src/gl_soft.c answers for the handful it
 * implements beyond GL 1.1 (glActiveTexture, glClientActiveTexture, glMultiDrawArrays) and for the GL 1.1 entry
 * points it implements (a caller that looks GL up by name: the Forge layer's LWJGL), and NULL for the rest, so the
 * chunk renderer takes its client-array path. */
void *glfb_proc(const char *name);

#endif
