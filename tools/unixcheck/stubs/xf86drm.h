/* Stub libdrm core header: just enough of <xf86drm.h> for src/platform_drm.c to be type-checked on a machine
 * with no libdrm.  Declarations only - nothing here is ever linked.  The prototypes match libdrm's, which is the
 * whole point: a call written against the wrong signature is exactly what this catches. */
#ifndef STUB_XF86DRM_H
#define STUB_XF86DRM_H

#include <stdint.h>
#include <stddef.h>

int drmAvailable(void);
int drmSetMaster(int fd);
int drmDropMaster(int fd);
int drmIsMaster(int fd);
int drmIoctl(int fd, unsigned long request, void *arg);
int drmGetCap(int fd, uint64_t capability, uint64_t *value);
int drmSetClientCap(int fd, uint64_t capability, uint64_t value);
char *drmGetDeviceNameFromFd2(int fd);

#define DRM_EVENT_CONTEXT_VERSION 4

typedef struct _drmEventContext {
    int version;
    void (*vblank_handler)(int fd, unsigned int sequence,
                           unsigned int tv_sec, unsigned int tv_usec, void *user_data);
    void (*page_flip_handler)(int fd, unsigned int sequence,
                              unsigned int tv_sec, unsigned int tv_usec, void *user_data);
    void (*page_flip_handler2)(int fd, unsigned int sequence,
                               unsigned int tv_sec, unsigned int tv_usec, unsigned int crtc_id, void *user_data);
    void (*sequence_handler)(int fd, uint64_t sequence, uint64_t ns, uint64_t user_data);
} drmEventContext, *drmEventContextPtr;

int drmHandleEvent(int fd, drmEventContextPtr evctx);

#endif
