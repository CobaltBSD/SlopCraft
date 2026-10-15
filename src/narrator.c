/* narrator.c - com.mojang.text2speech as Minecraft 1.12.2 uses it (Narrator.getNarrator, NarratorChatListener's
 * narrator): a daemon thread that takes the queued messages one at a time - checking the queue every 100 ms - strips
 * '<' and '>' from each and speaks it through the system's speech engine, waiting until it is spoken. clear() empties
 * the queue; what is being spoken goes on. active() says whether an engine was found when the game started; without
 * one the narrator is NarratorDummy's - never active, and the options say "Not available".
 *
 * The engines, looked up at run time so that none is needed to build or to run the game:
 *   Windows   SAPI 5 (the SpVoice COM object, through ole32.dll), as text2speech's NarratorWindows does
 *   Unix      eSpeak NG or eSpeak (libespeak-ng.so.1 / libespeak.so.1, synchronous playback), else
 *             speech-dispatcher (libspeechd.so.2; it queues on its side, so clear() cannot take back what it has)
 * Vanilla's own Linux narrator is Flite through a native wrapper of Mojang's; these are the engines a Unix desktop
 * has. */
#include "audio.h"
#include "util.h"
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

void narrator_start(void);
void narrator_init(void);
int  narrator_active(void);
void narrator_say(const char *text);
void narrator_clear(void);

#define NARRATOR_QUEUE 64
static AudioMutex *g_lock;
static char *g_queue[NARRATOR_QUEUE];
static int g_head, g_count;
static volatile int g_ready = -1;   /* -1 starting, 0 no engine, 1 an engine */
static int g_no_thread;             /* the thread could not be started (nothing is logged then, as before) */

/* ------------------------------------------------------------------ the engines */
#ifdef _WIN32
typedef struct SpVoiceVtbl SpVoiceVtbl;
typedef struct { const SpVoiceVtbl *v; } SpVoice;
struct SpVoiceVtbl {   /* ISpVoice: IUnknown, ISpNotifySource (7), ISpEventSource (3), then its own; Speak is the 21st */
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(SpVoice *, REFIID, void **);
    ULONG (STDMETHODCALLTYPE *AddRef)(SpVoice *);
    ULONG (STDMETHODCALLTYPE *Release)(SpVoice *);
    void *notify_source[7];
    void *event_source[3];
    void *set_output, *get_output_token, *get_output_stream, *pause, *resume, *set_voice, *get_voice;
    HRESULT (STDMETHODCALLTYPE *Speak)(SpVoice *, const WCHAR *, DWORD, ULONG *);
};
static SpVoice *g_voice;

static int engine_open(void) {
    static const GUID CLSID_SpVoice = {0x96749377, 0x3391, 0x11D2, {0x9E, 0xE3, 0x00, 0xC0, 0x4F, 0x79, 0x73, 0x96}};
    static const GUID IID_ISpVoice = {0x6C44DF74, 0x72B9, 0x4992, {0xA1, 0xEC, 0xEF, 0x99, 0x6E, 0x04, 0x22, 0xD4}};
    HMODULE ole = LoadLibraryA("ole32.dll");
    if (!ole) return 0;
    HRESULT (WINAPI *co_init)(void *, DWORD) =
        (HRESULT (WINAPI *)(void *, DWORD))(void (*)(void))GetProcAddress(ole, "CoInitializeEx");
    HRESULT (WINAPI *co_create)(REFCLSID, void *, DWORD, REFIID, void **) =
        (HRESULT (WINAPI *)(REFCLSID, void *, DWORD, REFIID, void **))(void (*)(void))GetProcAddress(ole, "CoCreateInstance");
    if (!co_init || !co_create) return 0;
    co_init(NULL, 0x2 /* COINIT_APARTMENTTHREADED */);
    void *voice = NULL;
    if (FAILED(co_create(&CLSID_SpVoice, NULL, CLSCTX_ALL, &IID_ISpVoice, &voice)) || !voice) return 0;
    g_voice = voice;
    return 1;
}

static void engine_say(const char *utf8) {
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, NULL, 0);
    if (n <= 0) return;
    WCHAR *w = malloc(sizeof(WCHAR) * (size_t)n);
    MultiByteToWideChar(CP_UTF8, 0, utf8, -1, w, n);
    g_voice->v->Speak(g_voice, w, 0 /* SPF_DEFAULT: synchronous */, NULL);
    free(w);
}
#else
/* dlopen / dlsym as weak references: where they live in a separate libdl that nothing loaded, there is no engine */
#pragma weak dlopen
#pragma weak dlsym
static int (*es_init)(int, int, const char *, int);
static int (*es_synth)(const void *, size_t, unsigned int, int, unsigned int, unsigned int, unsigned int *, void *);
static void *(*spd_open_fn)(const char *, const char *, const char *, int);
static int (*spd_say_fn)(void *, int, const char *);
static void *g_spd;

static void *lib_open(const char *const *names) {
    if (!dlopen) return NULL;
    for (int i = 0; names[i]; i++) {
        void *h = dlopen(names[i], RTLD_NOW | RTLD_LOCAL);
        if (h) return h;
    }
    return NULL;
}

static int engine_open(void) {
    static const char *const ESPEAK[] = {"libespeak-ng.so.1", "libespeak-ng.so", "libespeak.so.1", "libespeak.so", NULL};
    static const char *const SPEECHD[] = {"libspeechd.so.2", "libspeechd.so", NULL};
    void *h = lib_open(ESPEAK);
    if (h) {
        es_init = (int (*)(int, int, const char *, int))dlsym(h, "espeak_Initialize");
        es_synth = (int (*)(const void *, size_t, unsigned int, int, unsigned int, unsigned int, unsigned int *, void *))
            dlsym(h, "espeak_Synth");
        /* AUDIO_OUTPUT_SYNCH_PLAYBACK: espeak_Synth plays the text and returns when it is done */
        if (es_init && es_synth && es_init(3, 0, NULL, 0) > 0) return 1;
        es_synth = NULL;
    }
    h = lib_open(SPEECHD);
    if (h) {
        spd_open_fn = (void *(*)(const char *, const char *, const char *, int))dlsym(h, "spd_open");
        spd_say_fn = (int (*)(void *, int, const char *))dlsym(h, "spd_say");
        if (spd_open_fn && spd_say_fn && (g_spd = spd_open_fn("minecraft", "narrator", NULL, 0 /* SPD_MODE_SINGLE */)))
            return 1;
    }
    return 0;
}

static void engine_say(const char *utf8) {
    if (es_synth) es_synth(utf8, strlen(utf8) + 1, 0, 1 /* POS_CHARACTER */, 0, 1 /* espeakCHARS_UTF8 */, NULL, NULL);
    else if (g_spd) spd_say_fn(g_spd, 3 /* SPD_TEXT */, utf8);
}
#endif

/* ------------------------------------------------------------------ NarratorWindows / NarratorLinux.NarratorThread */
static void narrator_thread(void *arg) {
    (void)arg;
    g_ready = engine_open();
    if (!g_ready) return;   /* (the vanilla thread runs on regardless; with no engine it would have nothing to do) */
    for (;;) {
        char *msg = NULL;
        audio_mutex_lock(g_lock);
        if (g_count > 0) {
            msg = g_queue[g_head];
            g_head = (g_head + 1) % NARRATOR_QUEUE;
            g_count--;
        }
        audio_mutex_unlock(g_lock);
        if (msg) {
            char *w = msg;   /* replaceAll("[<>]", "") */
            for (char *r = msg; *r; r++) if (*r != '<' && *r != '>') *w++ = *r;
            *w = 0;
            engine_say(msg);
            free(msg);
        }
        audio_sleep_ms(100);
    }
}

/* Starts the thread that looks for an engine, without waiting for its answer. Finding one is a third of a second or
 * more on Windows (COM and the SAPI voice), all of it on that thread, so game.c starts it as early as it can and the
 * search runs while the window is created; narrator_init, where Narrator.getNarrator is called, then only waits for
 * what is left of it. Calling it more than once does nothing. */
void narrator_start(void) {
    if (g_lock) return;
    g_lock = audio_mutex_create();
    if (!audio_thread_start(narrator_thread, NULL)) { g_ready = 0; g_no_thread = 1; }
}

/* Narrator.getNarrator, at start-up: the thread looks for an engine; this waits for its answer (at most five seconds)
 * so that active() is settled from the first screen on */
void narrator_init(void) {
    static int done;
    if (done) return;
    done = 1;
    narrator_start();
    if (g_no_thread) return;
    for (int i = 0; i < 500 && g_ready < 0; i++) audio_sleep_ms(10);
    if (g_ready < 0) g_ready = 0;
    log_info(g_ready > 0 ? "Narrator library successfully loaded" : "Narrator not available: no text-to-speech engine");
}

int narrator_active(void) { return g_ready > 0; }

void narrator_say(const char *text) {
    if (g_ready <= 0 || !text) return;
    audio_mutex_lock(g_lock);
    if (g_count < NARRATOR_QUEUE) {
        g_queue[(g_head + g_count) % NARRATOR_QUEUE] = xstrdup(text);
        g_count++;
    }
    audio_mutex_unlock(g_lock);
}

void narrator_clear(void) {
    if (!g_lock) return;
    audio_mutex_lock(g_lock);
    while (g_count > 0) {
        free(g_queue[g_head]);
        g_head = (g_head + 1) % NARRATOR_QUEUE;
        g_count--;
    }
    audio_mutex_unlock(g_lock);
}
