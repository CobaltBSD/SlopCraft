/* audio_win32.c - waveOut output backend. A dedicated thread keeps a small ring of buffers queued on the
 * device; whenever the driver marks one done (CALLBACK_EVENT) it is refilled from the mix callback.
 * Link with -lwinmm. */
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include <stdlib.h>
#include <string.h>
#include "audio.h"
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
    HANDLE thread;
    volatile LONG quit;
    WAVEHDR hdr[NUM_BUFFERS];
    int inflight[NUM_BUFFERS];
    int16_t *data[NUM_BUFFERS];
    int next;
    AudioMixCallback cb;
    void *user;
    int open;
} W;

static DWORD WINAPI wave_thread(LPVOID arg) {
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
    return 0;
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
    W.thread = CreateThread(NULL, 0, wave_thread, NULL, 0, NULL);
    if (!W.thread) { audio_device_close(); return 0; }
    return 1;
}

void audio_device_close(void) {
    if (!W.open) return;
    if (W.thread) {
        InterlockedExchange(&W.quit, 1);
        SetEvent(W.event);
        WaitForSingleObject(W.thread, INFINITE);
        CloseHandle(W.thread);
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

struct AudioMutex { CRITICAL_SECTION cs; };

AudioMutex *audio_mutex_create(void) {
    AudioMutex *m = malloc(sizeof *m);
    if (m) InitializeCriticalSection(&m->cs);
    return m;
}
void audio_mutex_destroy(AudioMutex *m) { if (m) { DeleteCriticalSection(&m->cs); free(m); } }
void audio_mutex_lock(AudioMutex *m) { EnterCriticalSection(&m->cs); }
void audio_mutex_unlock(AudioMutex *m) { LeaveCriticalSection(&m->cs); }

struct AudioThread { HANDLE h; void (*fn)(void *); void *arg; };

static DWORD WINAPI thread_trampoline(LPVOID p) {
    AudioThread *t = p;
    t->fn(t->arg);
    return 0;
}

AudioThread *audio_thread_start(void (*fn)(void *arg), void *arg) {
    AudioThread *t = malloc(sizeof *t);
    if (!t) return NULL;
    t->fn = fn; t->arg = arg;
    t->h = CreateThread(NULL, 0, thread_trampoline, t, 0, NULL);
    if (!t->h) { free(t); return NULL; }
    return t;
}

void audio_thread_join(AudioThread *t) {
    if (!t) return;
    WaitForSingleObject(t->h, INFINITE);
    CloseHandle(t->h);
    free(t);
}

void audio_sleep_ms(int ms) { Sleep((DWORD)(ms < 0 ? 0 : ms)); }

double audio_time_seconds(void) {
    static LARGE_INTEGER freq;
    LARGE_INTEGER now;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&now);
    return (double)now.QuadPart / (double)freq.QuadPart;
}

#else
typedef int audio_win32_unused;
#endif /* _WIN32 */
