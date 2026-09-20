
#ifndef STUB_SNDIO_H
#define STUB_SNDIO_H
#include <stddef.h>
struct sio_hdl;
struct sio_par {
    unsigned int bits, bps, sig, le, msb, rchan, pchan, rate, bufsz, xrun, round, appbufsz;
    int __pad[3];
};
#define SIO_PLAY 1
#define SIO_REC 2
#define SIO_DEVANY "default"
#define SIO_LE_NATIVE 1
struct sio_hdl *sio_open(const char *name, unsigned int mode, int nbio);
void sio_close(struct sio_hdl *hdl);
void sio_initpar(struct sio_par *par);
int sio_setpar(struct sio_hdl *hdl, struct sio_par *par);
int sio_getpar(struct sio_hdl *hdl, struct sio_par *par);
int sio_start(struct sio_hdl *hdl);
int sio_stop(struct sio_hdl *hdl);
size_t sio_write(struct sio_hdl *hdl, const void *addr, size_t nbytes);
int sio_eof(struct sio_hdl *hdl);
#endif
