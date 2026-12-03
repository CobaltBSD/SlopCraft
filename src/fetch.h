/* fetch.h - the game files a vanilla 1.12.2 installation has, downloaded from Mojang's public servers into the layout
 * the client reads (fetch.c): what --fetch-assets / --fetch-libraries run, what the first-run screen (gui_fetch.c)
 * runs on a thread of its own when the default resources are missing, and what the front ends without a screen of
 * their own offer at a terminal then (fetch_offer_text). Nothing is ever downloaded unasked: the option, the
 * screen's Download button or a typed "y". */
#ifndef SC_FETCH_H
#define SC_FETCH_H

#include <stdint.h>

/* About how much a run downloads from nothing, for the first-run screen and the text prompt: the client jar and
 * the realms library (10 + 7 MB) and the 1.12 index's objects (about 130 MB); the libraries add about 35 MB more.
 * Measured on the 1.12.2 manifests; the screen says "about". */
#define FETCH_APPROX_MB           150
#define FETCH_LIBRARIES_APPROX_MB 35

/* The stages of a run, in order */
enum {
    FETCH_STAGE_MANIFEST,      /* the version manifest */
    FETCH_STAGE_VERSION,       /* the 1.12.2 version JSON */
    FETCH_STAGE_CLIENT,        /* the client jar and the realms library */
    FETCH_STAGE_INDEX,         /* the asset index */
    FETCH_STAGE_OBJECTS,       /* the index's objects */
    FETCH_STAGE_IMPORT,        /* the jar's default resources into resources/ (assets_import_jar): last, see below */
    FETCH_STAGE_LIBRARIES,     /* the version's libraries (FetchOptions.libraries) */
    FETCH_STAGE_DONE,
    FETCH_STAGE_COUNT
};

/* What fetch_run returns */
enum { FETCH_CANCELLED = -1, FETCH_ERROR = 0, FETCH_OK = 1 };

/* Where a run is. The counts are the current stage's: a stage of one file is "1 file", the objects stage is the
 * index's objects. A file that is already there and valid counts as done, with its bytes. */
typedef struct {
    int stage;                   /* FETCH_STAGE_* */
    int files_done, files_total, files_failed;
    int64_t bytes_done, bytes_total;   /* bytes_total 0: not known (yet) */
    int64_t bytes_downloaded;    /* the whole run's, over the network */
    char error[700];             /* why the run failed, or the first failure of a stage still going on; "" if none */
} FetchStatus;

/* Called on the fetching threads - one call at a time, under the run's lock, so it must not call back into the
 * run - whenever the status changes (often: every few KB of a download). */
typedef void (*FetchProgressFn)(void *ctx, const FetchStatus *st);

typedef struct {
    int libraries;               /* also the version's libraries (--fetch-libraries) */
    FetchProgressFn progress;    /* may be NULL */
    void *ctx;
    volatile int *cancel;        /* may be NULL; set non-zero (from any thread) to stop the run as soon as it can */
} FetchOptions;

/* Downloads into root, verifying every file's SHA-1 and size against Mojang's manifests and skipping the files that
 * are already there and valid:
 *   libraries/com/mojang/minecraft/1.12.2/minecraft-1.12.2-client.jar   the client jar
 *   assets/indexes/1.12.json, assets/objects/xx/<sha1>                  the asset index and every object in it
 *   resources/                                                          the jar's default resources, imported
 *                                                                       (assets_import_jar) once all of the above
 *                                                                       is in place
 *   libraries/<path>                                                    with libraries set: the version's libraries
 * Every file is written to <file>.part, checked and only then renamed into place, and resources/index.txt - what
 * the client takes for "the game files are there" (assets_init) - is written last of all, so a run that is
 * cancelled or fails leaves nothing the client would start from, and the next run resumes where it stopped: the
 * files that are there and valid are not downloaded again. Blocking (run it on a
 * thread of its own to stay responsive), multi-threaded inside, logs its progress. Returns FETCH_OK when every file
 * is in place, FETCH_CANCELLED when opt->cancel stopped it, FETCH_ERROR otherwise; the last status, with the
 * reason in error, goes to *last when that is not NULL. One run at a time per process. */
int fetch_run(const char *root, const FetchOptions *opt, FetchStatus *last);

/* --fetch-assets / --fetch-libraries: fetch_run with no progress callback and no cancel; 1 when complete */
int fetch_game_files(const char *root, int libraries);

/* A stage's name for a progress line: "the asset objects" */
const char *fetch_stage_name(int stage);

/* Where the files come from, for the first-run screen: the manifest's host ("piston-meta.mojang.com"), or the
 * stand-in's URL when SC_FETCH_MANIFEST names one (into buf) */
const char *fetch_manifest_source(char *buf, int n);

/* The front ends that have no screen to ask on before the game is up (the terminal one, the headless client, the
 * dedicated server), when the default resources are missing: says on stderr what is missing, where the files come
 * from and about how much is downloaded, and asks "Download them now? [y/N]" on stdin; "y" runs fetch_run (its
 * progress is the log's lines), and a failed run asks whether to try again. Returns 1 when the files are in place
 * and start-up can go on, 0 when the player declined, the run failed - or nobody can be asked: stdin and stderr are
 * not both terminals, and then nothing is printed and nothing downloaded (the caller's own message says how to get
 * the files). SC_FETCH_ASK=1 asks whatever stdin and stderr are (testing: the answer comes from a pipe). */
int fetch_offer_text(const char *root);

#endif
