/* Stub <linux/kd.h>: the console mode ioctls src/drm_input_evdev.c uses to take the text console away from the
 * kernel and give it back.  Real values. */
#ifndef STUB_LINUX_KD_H
#define STUB_LINUX_KD_H

#define KDGETMODE 0x4B3B
#define KDSETMODE 0x4B3A
#define KD_TEXT     0x00
#define KD_GRAPHICS 0x01

#define KDGKBMODE 0x4B44
#define KDSKBMODE 0x4B45
#define K_RAW       0x00
#define K_XLATE     0x01
#define K_MEDIUMRAW 0x02
#define K_UNICODE   0x03
#define K_OFF       0x04

#define KDGKBENT 0x4B46
#define KDSKBENT 0x4B47

#endif
