/* Stub <linux/input.h>: the struct, the event types and the ioctls src/drm_input_evdev.c reads.  struct
 * input_event has the kernel's layout, and the EV_/REL_/KEY_ constants have the kernel's values - the key code
 * mapping in that file is built on those numbers being what they are. */
#ifndef STUB_LINUX_INPUT_H
#define STUB_LINUX_INPUT_H

#include <sys/time.h>
#include <stdint.h>

struct input_event {
    struct timeval time;
    uint16_t type;
    uint16_t code;
    int32_t value;
};

#define EV_SYN 0x00
#define EV_KEY 0x01
#define EV_REL 0x02
#define EV_ABS 0x03
#define EV_MSC 0x04
#define EV_SW  0x05
#define EV_LED 0x11
#define EV_SND 0x12
#define EV_REP 0x14
#define EV_MAX 0x1f
#define EV_CNT (EV_MAX + 1)

#define SYN_REPORT 0
#define SYN_CONFIG 1

#define REL_X      0x00
#define REL_Y      0x01
#define REL_Z      0x02
#define REL_HWHEEL 0x06
#define REL_DIAL   0x07
#define REL_WHEEL  0x08
#define REL_MISC   0x09
#define REL_MAX    0x0f
#define REL_CNT    (REL_MAX + 1)

#define KEY_MAX 0x2ff
#define KEY_CNT (KEY_MAX + 1)

#define ABS_MAX 0x3f
#define ABS_CNT (ABS_MAX + 1)

/* The real macros build an _IOC() request word; the front end only ever passes them to ioctl(2), so the stub
 * only has to produce something of the right type. */
#define EVIOCGVERSION      0x80044501UL
#define EVIOCGID           0x80084502UL
#define EVIOCGNAME(len)    ((unsigned long)0x80004506UL + (unsigned long)(len))
#define EVIOCGPHYS(len)    ((unsigned long)0x80004507UL + (unsigned long)(len))
#define EVIOCGBIT(ev, len) ((unsigned long)0x80004520UL + (unsigned long)(ev) + (unsigned long)(len))
#define EVIOCGRAB          0x40044590UL

#endif
