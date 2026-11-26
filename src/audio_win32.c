/* audio_win32.c - waveOut output backend. A dedicated thread keeps a small ring of buffers queued on the
 * device; whenever the driver marks one done (CALLBACK_EVENT) it is refilled from the mix callback.
 * Link with -lwinmm. The threading helpers of audio.h come from audio_thread.inc. */
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include <stdlib.h>
#include <string.h>
#include "audio.h"
#include "audio_thread.inc"
#include "util.h"   /* log_info */

/* 4 x 1024 frames is ~23 ms per buffer and a ~93 ms ring at 44.1 kHz. Four buffers rather than two or three: the
 * refill loop below takes the mixer lock, which the game thread also holds inside play_sound, so the extra slack
 * absorbs lock contention and scheduling hiccups without underrunning. Shrinking the ring to shorten the latency
 * was tried and produced audible breakup: at 512 frames a game thread running at 30 fps cannot always refill in
 * time, and the audible delay is not here anyway (see the note in audio.h). The wait timeout must stay well under
 * the ring, or a missed completion event becomes a guaranteed gap. */
#define NUM_BUFFERS 4
#define BUFFER_FRAMES 1024

static struct {
    HWAVEOUT wo;
    HANDLE event;
    ScThread thread;
    volatile LONG quit;
    WAVEHDR hdr[NUM_BUFFERS];
    int inflight[NUM_BUFFERS];
    int16_t *data[NUM_BUFFERS];
    int next;
    AudioMixCallback cb;
    void *user;
    int open;
} W;

static void wave_thread(void *arg) {
    (void)arg;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    while (!W.quit) {
        /* buffers complete in queue order, which is cyclic, so refill starting at `next` */
        for (int k = 0; k < NUM_BUFFERS && !W.quit; k++) {
            int i = W.next;
            WAVEHDR *h = &W.hdr[i];
            if (W.inflight[i] && !(h->dwFlags & WHDR_DONE)) break;
            W.cb(W.user, W.data[i], BUFFER_FRAMES);
            h->dwBufferLength = BUFFER_FRAMES * 4;
            h->dwFlags &= ~(DWORD)WHDR_DONE;
            if (waveOutWrite(W.wo, h, sizeof *h) != MMSYSERR_NOERROR) { W.inflight[i] = 0; break; }
            W.inflight[i] = 1;
            W.next = (W.next + 1) % NUM_BUFFERS;
        }
        WaitForSingleObject(W.event, 20);
    }
}

int audio_device_open(int rate, AudioMixCallback cb, void *user) {
    if (W.open) return 1;
    memset(&W, 0, sizeof W);
    if (waveOutGetNumDevs() == 0) return 0;
    W.cb = cb; W.user = user;
    W.event = CreateEventA(NULL, FALSE, FALSE, NULL);
    if (!W.event) return 0;
    WAVEFORMATEX fmt;
    memset(&fmt, 0, sizeof fmt);
    fmt.wFormatTag = WAVE_FORMAT_PCM;
    fmt.nChannels = 2;
    fmt.nSamplesPerSec = (DWORD)rate;
    fmt.wBitsPerSample = 16;
    fmt.nBlockAlign = 4;
    fmt.nAvgBytesPerSec = (DWORD)rate * 4;
    if (waveOutOpen(&W.wo, WAVE_MAPPER, &fmt, (DWORD_PTR)W.event, 0, CALLBACK_EVENT) != MMSYSERR_NOERROR) {
        CloseHandle(W.event);
        memset(&W, 0, sizeof W);
        return 0;
    }
    for (int i = 0; i < NUM_BUFFERS; i++) {
        W.data[i] = calloc(BUFFER_FRAMES, 4);
        W.hdr[i].lpData = (LPSTR)W.data[i];
        W.hdr[i].dwBufferLength = BUFFER_FRAMES * 4;
        if (!W.data[i] || waveOutPrepareHeader(W.wo, &W.hdr[i], sizeof W.hdr[i]) != MMSYSERR_NOERROR) {
            for (int j = 0; j <= i; j++) {
                if (W.data[j] && j < i) waveOutUnprepareHeader(W.wo, &W.hdr[j], sizeof W.hdr[j]);
                free(W.data[j]);
            }
            waveOutClose(W.wo);
            CloseHandle(W.event);
            memset(&W, 0, sizeof W);
            return 0;
        }
    }
    /* Which device the WAVE_MAPPER picked. Worth logging: on a remote desktop session it is "Remote Audio", and
     * the redirection to the client adds far more latency than this ring does - the delay is not ours to shorten. */
    {
        UINT n = waveOutGetNumDevs();
        log_info("audio: %d x %d frames (%.0f ms) buffered, %u waveOut device(s)", NUM_BUFFERS, BUFFER_FRAMES,
                 (double)(NUM_BUFFERS * BUFFER_FRAMES) * 1000.0 / (double)rate, n);
        for (UINT i = 0; i < n && i < 8; i++) {
            WAVEOUTCAPSA caps;
            if (waveOutGetDevCapsA(i, &caps, sizeof caps) == MMSYSERR_NOERROR)
                log_info("audio:   device %u: %s", i, caps.szPname);
        }
    }
    W.open = 1;
    if (!sc_thread_start(&W.thread, wave_thread, NULL)) { W.thread = NULL; audio_device_close(); return 0; }
    return 1;
}

void audio_device_close(void) {
    if (!W.open) return;
    if (W.thread) {
        InterlockedExchange(&W.quit, 1);
        SetEvent(W.event);
        sc_thread_join(&W.thread);
    }
    waveOutReset(W.wo);
    for (int i = 0; i < NUM_BUFFERS; i++) {
        waveOutUnprepareHeader(W.wo, &W.hdr[i], sizeof W.hdr[i]);
        free(W.data[i]);
    }
    waveOutClose(W.wo);
    CloseHandle(W.event);
    memset(&W, 0, sizeof W);
}

#else
typedef int audio_win32_unused;
#endif /* _WIN32 */
