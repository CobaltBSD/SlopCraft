/* Stub <dlfcn.h> for type-checking Unix code on Windows: src/platform_tty.c loads libX11 at run time (check_tty.c). */
#ifndef STUB_DLFCN_H
#define STUB_DLFCN_H
#define RTLD_NOW 2
#define RTLD_LOCAL 0
void *dlopen(const char *file, int mode);
void *dlsym(void *handle, const char *name);
int dlclose(void *handle);
#endif
