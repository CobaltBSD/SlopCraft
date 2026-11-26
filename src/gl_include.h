/* gl_include.h - <GL/gl.h>, on Windows without <windows.h>.
 *
 * The Windows <GL/gl.h> (mingw-w64's, and the SDK's) needs two macros of <windows.h>, WINGDIAPI and APIENTRY, and
 * includes the whole of <windows.h> itself when they are not defined - which costs every file that draws more than
 * half a second of compiling, about a fifth of a clean build in the 60 or so files that include render.h,
 * textures.h or render_gl.h. They are defined here exactly as minwindef.h, winnt.h and wingdi.h define them, so a
 * file that includes <windows.h> afterwards (the platform layer, a file that calls Win32) redefines them
 * identically, which C allows without a word. Elsewhere this is <GL/gl.h> and nothing more; the headless and
 * software builds' own <GL/gl.h> (src/headless, src/soft) take APIENTRY from here or define it empty. */
#ifndef SC_GL_INCLUDE_H
#define SC_GL_INCLUDE_H

#ifdef _WIN32
#ifndef WINAPI
#define WINAPI __stdcall
#endif
#ifndef APIENTRY
#define APIENTRY WINAPI
#endif
#ifndef DECLSPEC_IMPORT
#define DECLSPEC_IMPORT __declspec (dllimport)
#endif
#ifndef WINGDIAPI
#define WINGDIAPI DECLSPEC_IMPORT
#endif
#endif
#include <GL/gl.h>

#endif
