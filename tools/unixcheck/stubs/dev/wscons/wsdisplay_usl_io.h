/* Stub <dev/wscons/wsdisplay_usl_io.h>: the USL virtual-terminal ioctls wscons provides beside its own, which
 * src/drm_input_wscons.c uses for VT switching.  They are deliberately the same names and the same struct as
 * Linux's <linux/vt.h> - wscons implements the old System V console interface - and the two stubs are separate
 * only because the two source files are compiled separately. */
#ifndef STUB_WSDISPLAY_USL_IO_H
#define STUB_WSDISPLAY_USL_IO_H

struct vt_mode {
    char mode;
    char waitv;
    short relsig;
    short acqsig;
    short frsig;
};

#define VT_AUTO    0
#define VT_PROCESS 1
#define VT_ACKACQ  2

#define VT_FALSE 0
#define VT_TRUE  1

struct vt_stat {
    unsigned short v_active;
    unsigned short v_signal;
    unsigned short v_state;
};

#define VT_OPENQRY    0x40047601UL
#define VT_SETMODE    0x80067602UL
#define VT_GETMODE    0x40067603UL
#define VT_RELDISP    0x20007604UL
#define VT_ACTIVATE   0x20007605UL
#define VT_WAITACTIVE 0x20007606UL
#define VT_GETACTIVE  0x40047607UL
#define VT_GETSTATE   0x40067664UL

#endif
