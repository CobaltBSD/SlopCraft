/* Stub <dlfcn.h> for type-checking Unix code on Windows: src/platform_tty.c loads libX11 at run time (check_tty.c),
 * and the Forge layer loads the JVM (src/forge/forge_jvm.c) and looks itself up (src/forge/forge_ext.c,
 * check_forge.c). POSIX's names and signatures. */
#ifndef STUB_DLFCN_H
#define STUB_DLFCN_H
#define RTLD_LAZY 1
#define RTLD_NOW 2
#define RTLD_LOCAL 0
#define RTLD_GLOBAL 0x100
void *dlopen(const char *file, int mode);
void *dlsym(void *handle, const char *name);
char *dlerror(void);
int dlclose(void *handle);
#endif
