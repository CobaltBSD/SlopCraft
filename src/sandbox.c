/* sandbox.c - OpenBSD unveil(2) and pledge(2).  Nothing here compiles to anything on other systems.
 *
 * The client is a large C program that speaks to an X server, a GL driver it does not control, a sound daemon and
 * the network, so the two OpenBSD mitigations are worth having even though the Java client has nothing like them.
 *
 * pledge is MANDATORY: if it fails the process exits.  A sandbox that silently does not happen is worse than no
 * sandbox, because the log line scrolls past and everyone assumes it worked.  The promise list is therefore
 * deliberately on the generous side - every promise below is there because some call the client or a library it
 * loads actually makes needs it, but where the need comes from the GL driver rather than from our own code the
 * promise is kept anyway and says so, since the driver differs between machines and a missing promise is a
 * SIGABRT, not an error return.
 *
 * unveil is on by default too, and SC_NO_UNVEIL=1 turns just the filesystem half off (pledge still applies) for
 * the case of a driver that reaches for a path this list does not know about.  That escape hatch is a concession
 * to Mesa, which loads drivers and writes its shader cache from paths that vary between systems.
 */
#include "sandbox.h"

#ifndef __OpenBSD__

void sandbox_unveil(const char *path, const char *perms) { (void)path; (void)perms; }
void sandbox_unveil_dir(const char *path) { (void)path; }
void sandbox_unveil_parent(const char *file) { (void)file; }
void sandbox_lock(int headless) { (void)headless; }
void sandbox_lock_server(void) {}
void sandbox_lock_fetch(void) {}

#else

#include "memprofile.h"
#include "util.h"
#include <unistd.h>
#include <errno.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

static int unveil_off(void) {
    const char *s = getenv("SC_NO_UNVEIL");
    return s && s[0] && strcmp(s, "0");
}

/* One path.  ENOENT is not an error: the system paths below are a superset of what any one machine has (no
 * /dev/dri on a framebuffer-only box, no /tmp/sndio without sndiod), and unveiling a path that is not there is
 * simply nothing to add to the view.  Anything else is a real failure and is fatal - a half-applied view would
 * leave the process thinking it is confined when it is not. */
void sandbox_unveil(const char *path, const char *perms) {
    if (!path || !path[0] || unveil_off()) return;
    if (unveil(path, perms) == -1 && errno != ENOENT)
        fatal("unveil(\"%s\", \"%s\") failed: %s", path, perms, strerror(errno));
}

void sandbox_unveil_dir(const char *path) {
    if (!path || !path[0] || unveil_off()) return;
    dir_create_all(path);        /* unveil of a path that does not exist yet fails with ENOENT */
    sandbox_unveil(path, "rwc");
}

void sandbox_unveil_parent(const char *file) {
    char dir[1400];
    const char *slash;
    if (!file || !file[0] || unveil_off()) return;
    slash = strrchr(file, '/');
    if (!slash) { sandbox_unveil(".", "rwc"); return; }
    snprintf(dir, sizeof dir, "%.*s", (int)(slash - file), file);
    sandbox_unveil_dir(dir[0] ? dir : "/");
}

/* $HOME-relative path, unveiled only when HOME is set to something absolute. */
static void unveil_home(const char *rel, const char *perms, int create) {
    const char *home = getenv("HOME");
    char path[1400];
    if (!home || home[0] != '/') return;
    snprintf(path, sizeof path, "%s/%s", home, rel);
    if (create) sandbox_unveil_dir(path);
    else sandbox_unveil(path, perms);
}

/* The trust anchors src/tls/net_tls.c reads for the first https:// download (a server's resource pack).  Its SSL_CTX
 * is made on first use, which is long after the lock, so whatever it reads has to be in the view: the JRE's
 * cacerts under $JAVA_HOME when that is a Java 8 (net_tls.c passes any other over, and its lib/modules test would
 * not see through the view: such a home is left out of it instead; a JDK under <root>/tools is inside the root,
 * readable already), else what SSL_CTX_set_default_verify_paths names - LibreSSL's /etc/ssl/cert.pem, and the
 * hashed /etc/ssl/certs directory beside it.  The two of them only: /etc/ssl/private stays out of the view. */
static void unveil_trust_store(void) {
    const char *jh = getenv("JAVA_HOME");
    char p[1400];
    if (jh && jh[0]) snprintf(p, sizeof p, "%s/lib/modules", jh);
    if (jh && jh[0] && !file_exists(p)) {
        snprintf(p, sizeof p, "%s/jre/lib/security/cacerts", jh);   /* a Java 8 JDK */
        sandbox_unveil(p, "r");
        snprintf(p, sizeof p, "%s/lib/security/cacerts", jh);       /* a Java 8 JRE */
        sandbox_unveil(p, "r");
    }
    sandbox_unveil("/etc/ssl/cert.pem", "r");
    sandbox_unveil("/etc/ssl/certs", "r");
}

/* The paths that are not ours: the X server, the GL driver, sndio and the resolver.  Only for the windowed
 * build - the headless one talks to none of them. */
static void unveil_system_paths(void) {
    const char *env;

    /* Direct rendering.  /dev/dri/card* and /dev/dri/renderD* are what libdrm opens; /dev/drm0 is OpenBSD's
     * own DRM control node. */
    sandbox_unveil("/dev/dri", "rw");
    sandbox_unveil("/dev/drm0", "rw");

#ifdef SC_DRM
    /* The DRM/KMS front end (make drm), which drives the display itself instead of asking an X server to.  It
     * opens more device nodes than the X11 build does and keeps them open for the whole run, so they have to be
     * in the view - and, more to the point, the console it took is given back through them.
     *   /dev/wskbd, /dev/wsmouse   the wscons multiplexers src/drm_input_wscons.c reads (wskbd0 and wsmouse0
     *                              are the individual devices it falls back to)
     *   /dev/ttyC*                 the wsdisplay screens: WSDISPLAYIO_SMODE and the USL VT ioctls go here
     *   /dev/tty                   the process's own terminal, which is normally one of those
     * ENOENT is not an error here (see sandbox_unveil), and on a machine with no wscons none of these exist. */
    sandbox_unveil("/dev/wskbd", "rw");
    sandbox_unveil("/dev/wskbd0", "rw");
    sandbox_unveil("/dev/wsmouse", "rw");
    sandbox_unveil("/dev/wsmouse0", "rw");
    {
        char p[32];
        int i;
        for (i = 0; i < 6; i++) {
            snprintf(p, sizeof p, "/dev/ttyC%d", i);
            sandbox_unveil(p, "rw");
        }
    }
    sandbox_unveil("/dev/ttyCcfg", "rw");
#endif

    /* The X11 socket directory.  A connect(2) to a unix socket is a write to its path; the display can also be
     * a TCP one, which needs no path at all (the inet promise covers it).  The terminal front end (make tty)
     * uses X too, when the terminal runs under it: src/platform_tty.c dlopens libX11 (from /usr/X11R6, below)
     * and connects in plat_init, before this lock, to read the real key state; after the lock it only reads
     * and writes on that connection.  Nothing here is specific to it - this list is the one it shares with the
     * X11 build - but nothing on it may go without breaking that either. */
    sandbox_unveil("/tmp/.X11-unix", "rw");
    /* Mesa's DRI3 path gives every back buffer it allocates a shared-memory fence, and OpenBSD's libxshmfence makes
     * one with shm_mkstemp(3): a new file /tmp/<hash>.shm, unlinked at once. The first buffers are made before this
     * lock, so a sandbox that hid /tmp let the game start normally and broke it later: growing the window needs new
     * back buffers, their allocation failed, and Mesa went on presenting the old-sized one (the area the window
     * gained stayed frozen); and with vsync on, a frame that finds every buffer still queued for display allocates
     * one more, which failed the same way and drew into a buffer being shown - flicker, on the heavy frames of
     * walking through new terrain. The names are hashes, so nothing narrower than the directory will do. */
    sandbox_unveil("/tmp", "rwc");
    /* Xlib re-reads the authority file when it opens a second display connection. */
    env = getenv("XAUTHORITY");
    if (env && env[0] == '/') sandbox_unveil(env, "r");
    else unveil_home(".Xauthority", "r", 0);

    /* sndio.  With sndiod running libsndio connects to a socket under /tmp/sndio-<uid>; without it, it opens the
     * raw device directly (the audio promise).  The backend reopens the device when sndiod is restarted, so this
     * has to keep working after the sandbox is up. */
    sandbox_unveil("/tmp/sndio", "rw");
    {
        char p[64];
        snprintf(p, sizeof p, "/tmp/sndio-%u", (unsigned)getuid());
        sandbox_unveil(p, "rw");
        snprintf(p, sizeof p, "/tmp/aucat-%u", (unsigned)getuid());   /* the pre-2019 name */
        sandbox_unveil(p, "rw");
    }
    sandbox_unveil("/dev/audio0", "rw");
    sandbox_unveil("/dev/audioctl0", "rw");
    unveil_home(".sndio", "rwc", 0);         /* the sndiod authentication cookie */

    /* The shared libraries: X11 and Mesa live in /usr/X11R6, ports in /usr/local, ld.so and libc in /usr/lib.
     * Read only.  The GL driver is dlopened during plat_init, before this runs, but a driver that loads a second
     * module lazily (llvmpipe falling back, a vendor layer) would fail without it.  dlopen needs no "x": ld.so
     * open(2)s the object for reading and mmap(2)s it, and mapping it executable is the prot_exec promise's
     * business, not unveil's - "x" is execve(2)'s permission, and nothing under these trees is exec'd by the
     * game except the launchers below. */
    sandbox_unveil("/usr/X11R6", "r");
    sandbox_unveil("/usr/local", "r");
    sandbox_unveil("/usr/lib", "r");
    sandbox_unveil("/usr/libexec", "r");
    sandbox_unveil("/usr/share", "r");       /* locale and terminfo */
    sandbox_unveil("/etc/X11", "r");
#ifdef SC_TTY
    /* The terminal front end's curses (src/tty_curses.c) loads its terminfo entry in plat_init, before this lock:
     * OpenBSD's from /usr/share/misc/terminfo.db, others' from /usr/share/terminfo, both inside /usr/share above.
     * An entry can also come from $TERMINFO, a $TERMINFO_DIRS list or ~/.terminfo; they are read-only in the view
     * too, so that nothing curses looks at again later (a library that re-reads on a resize, say) has gone. */
    {
        const char *ti = getenv("TERMINFO"), *dirs = getenv("TERMINFO_DIRS");
        if (ti && ti[0] == '/') sandbox_unveil(ti, "r");
        while (dirs && *dirs) {
            const char *colon = strchr(dirs, ':');
            size_t n = colon ? (size_t)(colon - dirs) : strlen(dirs);
            char p[1024];
            if (n > 0 && n < sizeof p && dirs[0] == '/') {
                memcpy(p, dirs, n);
                p[n] = 0;
                sandbox_unveil(p, "r");
            }
            dirs = colon ? colon + 1 : NULL;
        }
        unveil_home(".terminfo", "r", 0);
    }
#endif

    /* Mesa's on-disk shader cache: $MESA_SHADER_CACHE_DIR, else $XDG_CACHE_HOME/mesa_shader_cache, else
     * ~/.cache.  It is written while the game runs, and it takes a flock on its index. */
    env = getenv("MESA_SHADER_CACHE_DIR");
    if (env && env[0] == '/') sandbox_unveil_dir(env);
    env = getenv("XDG_CACHE_HOME");
    if (env && env[0] == '/') sandbox_unveil_dir(env);
    else unveil_home(".cache", "rwc", 1);

    /* Name resolution: net_dns.c reads resolv.conf itself, and getaddrinfo(3) reads all three. */
    sandbox_unveil("/etc/resolv.conf", "r");
    sandbox_unveil("/etc/hosts", "r");
    sandbox_unveil("/etc/services", "r");

#ifndef SC_DRM
    /* xdg-open / firefox for a chat link or the "open folder" buttons (platform_x11.c plat_open_url, execlp in a
     * grandchild).  Only the two programs it execs, where the packages put them, and /bin/sh: xdg-open is a
     * "#!/bin/sh" script, and the kernel looks the interpreter up within the same execve(2), under this view.
     * execlp tries every directory of PATH in turn; in the others the name is simply not there (ENOENT) and it
     * goes on to the next.  What the launcher and the browser then do is not bounded by this view: execve(2)
     * leaves the unveil state behind with the old image, and pledge is not carried across either (no
     * execpromises).  The DRM front end execs nothing and has no exec promise, so it unveils none of this. */
    sandbox_unveil("/usr/local/bin/xdg-open", "rx");
    sandbox_unveil("/usr/local/bin/firefox", "rx");
    sandbox_unveil("/bin/sh", "rx");
#endif

    unveil_trust_store();                    /* https:// resource packs (net_http.c) */
    sandbox_unveil("/dev/urandom", "r");     /* net_crypto.c, for the multiplayer handshake */
    sandbox_unveil("/dev/null", "rw");
    sandbox_unveil("/dev/tty", "rw");        /* the terminal front end; it only uses stdin/stdout, but cheap */
}

static void unveil_system_paths_headless(void) {
    sandbox_unveil("/etc/resolv.conf", "r");
    sandbox_unveil("/etc/hosts", "r");
    sandbox_unveil("/etc/services", "r");
    unveil_trust_store();                    /* the headless client downloads a server's resource pack too */
    sandbox_unveil("/dev/urandom", "r");
    sandbox_unveil("/dev/null", "rw");
}

/* The dedicated server (server_main.c): files and the network, as the headless client, minus what only a client
 * does - it downloads nothing (no trust store), resolves no server address after it has bound its own (but RCON
 * and query run on, and "dns" with the resolver's files is cheaper than an abort on some later lookup), and
 * never needs /dev/urandom (arc4random_buf). localtime(3) may re-read the zone file, so the zone database is in. */
static void unveil_system_paths_server(void) {
    sandbox_unveil("/etc/resolv.conf", "r");
    sandbox_unveil("/etc/hosts", "r");
    sandbox_unveil("/etc/services", "r");
    sandbox_unveil("/etc/localtime", "r");
    sandbox_unveil("/usr/share/zoneinfo", "r");
    sandbox_unveil("/dev/null", "rw");
}

/* The full client.  Why each promise is here:
 *   stdio     everything.
 *   rpath     resources/, assets/, saves, /etc/resolv.conf, /dev/urandom.
 *   wpath     options.txt, region files, screenshots, servers.dat.
 *   cpath     dir_create_all for saves/ and screenshots/, new region files, and deleting a world from the menu.
 *   flock     Mesa's shader cache locks its index file.  (driver)
 *   unix      the X11 socket and the sndiod socket (the terminal front end's X11 key state too, though it
 *             connects before this point).
 *   sendfd    DRI3 and Present hand buffer descriptors to the X server; libsndio passes one too.  (driver)
 *   recvfd    the X server hands descriptors back.  (driver)
 *   inet      multiplayer, and the DNS queries net_dns.c sends itself.
 *   dns       getaddrinfo(3) for the server address.
 *   mcast     net_lan.c joins 224.0.2.60:4445 to find LAN worlds (IP_ADD_MEMBERSHIP, and IP_DROP_MEMBERSHIP on
 *             the way out).  setsockopt of an option a promise does not cover aborts the process, and the LAN
 *             browser is opened long after this point, so it cannot be left out.
 *   proc      plat_open_url double-forks.
 *   exec      ... and execs xdg-open or firefox in the grandchild.
 *   prot_exec Mesa's llvmpipe JIT maps executable pages; dlopen of a DRI driver does too, and so does the JVM
 *             the Forge layer starts (forge_boot runs before this point, but HotSpot goes on compiling for the
 *             whole run).  LuaJIT's own JIT needs it too in a build with the Lua layer.  (driver)
 *   drm       the ioctls on /dev/dri.  (driver)
 *   audio     sndio's raw device when sndiod is not running.
 *   tty       the terminal front end (make tty) puts stdin in raw mode and puts it back on the way out;
 *             tcsetattr is TIOCSETAF (TIOCSETAW from curses' endwin), and a resize is TIOCGWINSZ, which stdio
 *             alone does not cover.  plat_is_headless() is the only thing
 *             this function can ask, and the terminal front end answers 0 like the windowed ones, so the promise
 *             has to be in the list they share.  The X11 build never uses it.
 * The five marked (driver) are not needed by any line of this codebase.  They are needed by whatever GL or audio
 * stack the machine happens to have, they differ between machines, and getting one wrong aborts the process
 * rather than failing a call - so they stay in even where a particular driver would not use them.
 *   ps        the debug screen's memory lines (gui_sysinfo.c, util_process_memory) read this process's own
 *             kinfo_proc - sysctl kern.proc.pid.<own pid> - which is the only way OpenBSD says how much memory a
 *             process has resident now (there is no /proc).  pledge has no promise for "only my own entry", so
 *             this one lets the client read the process table as ps(1) does; nothing in the client looks at any
 *             other process.
 *   vminfo    the high memory profile (memprofile.c) sizes its caches by how much memory the machine has free now,
 *             and on OpenBSD that is sysctl vm.uvmexp - free and inactive pages, what top(1) shows - which only
 *             this promise allows.  It reads the system's counters and nothing of any process.  (hw.physmem64,
 *             the machine's total, is allowed by stdio.)  memp_allow_vmstat is told whether the list has it, so
 *             a kernel that drops the promise costs the cache sizing, not the process.
 * Threads need no promise.
 *
 * "tmppath" WAS in this list, for the files the GL driver and sndio create under /tmp, and it had to come out.
 * OpenBSD deleted the promise from the kernel on 2026-02-26 ("pledge \"tmppath\" goes away because it sucks"),
 * so from 7.9 onwards passing it is not a narrower sandbox, it is EINVAL - the whole call fails and this
 * function kills the process before the first frame.  Nothing is lost by dropping it: rpath/wpath/cpath are
 * already here, which is what pledge(2) now names as the replacement, and what actually bounds /tmp is unveil.
 * The view lets /tmp itself through in the windowed builds, for the GL driver's xshmfence files (see
 * unveil_system_paths). */
#define PLEDGE_FULL "stdio rpath wpath cpath flock unix sendfd recvfd inet dns mcast proc exec prot_exec drm audio tty ps vminfo"

/* The headless build opens no display, no GL driver and no audio device (sound_init_offline), and its
 * plat_open_url only logs - so everything above that exists for a driver, a socket or a subprocess goes.  What is
 * left is files and the network, which is a good demonstration of what the windowed build is paying for.  No ps
 * either: there is no debug screen, and util_process_memory is told so and reports the peak instead.  mcast
 * stays: a script can open the multiplayer screen, and the LAN detector runs there too.  prot_exec comes back in a
 * build with something that compiles machine code while it runs: LuaJIT's JIT (SC_HAVE_LUA) mprotects its traces
 * executable as it records them, and the JVM of the Forge layer (FORGE) goes on JIT-compiling for the whole run -
 * both after this lock, and either one without the promise is a SIGABRT at its first compiled trace.  vminfo stays,
 * for the high memory profile, which the headless client has as well. */
#if defined(SC_HAVE_LUA) || defined(FORGE)
#define PLEDGE_JIT " prot_exec"
#else
#define PLEDGE_JIT ""
#endif
#define PLEDGE_HEADLESS "stdio rpath wpath cpath inet dns mcast vminfo" PLEDGE_JIT

/* The dedicated server (sandbox_lock_server): the headless list minus mcast - it has no multiplayer screen and no
 * LAN detector, and it never opens to LAN either (that is the integrated server's /publish) - so files (the
 * world, the player data, the JSON lists, crash reports), the listening socket, RCON and query, and the
 * resolver.  No flock: session.lock is written, not locked, as vanilla's is.  No proc or exec: nothing is started.
 * prot_exec only for the Lua mods' JIT; the Forge layer does not run on the dedicated server. */
#ifdef SC_HAVE_LUA
#define PLEDGE_SERVER "stdio rpath wpath cpath inet dns prot_exec"
#else
#define PLEDGE_SERVER "stdio rpath wpath cpath inet dns"
#endif

/* The DRM/KMS front end (make drm) is the windowed list minus two promises and plus nothing:
 *   proc, exec  go.  plat_open_url on a bare console has nothing to hand a URL to and only logs it, so nothing
 *               in this build forks or execs anything, and a front end that owns the whole screen is exactly
 *               where not being able to start a process is worth having.
 *   drm         is doing real work for the first time: every mode set, page flip, dumb buffer and master
 *               handover is an ioctl on /dev/dri/card0 that this promise covers.  In the X11 build it is there
 *               for Mesa; here it is ours.
 *   tty         covers the wscons ioctls: WSDISPLAYIO_GMODE/SMODE on the screen and the USL VT_* ioctls beside
 *               them.  This is the one promise in the list whose coverage is not certain from reading the
 *               manual page - pledge's ioctl whitelist is a kernel table, it differs between releases, and an
 *               ioctl a promise does not cover kills the process rather than failing.  It is not left to luck:
 *               everything the restore path does with an ioctl, both kernels also do by themselves when the
 *               last descriptor is closed, and closing happens on _exit however the process dies.  So the worst
 *               case of a promise that turns out to be too narrow is a SIGABRT on the way out with the console
 *               already restored, not a dead machine.  If it ever does abort, the fix is a wider promise here
 *               and not a weaker sandbox.
 *   unix, sendfd, recvfd, prot_exec, flock, ps, vminfo
 *               stay (ps for the debug screen's memory lines and vminfo for the high memory profile, as in the
 *               windowed list): sndio still speaks over a socket, and the hardware build still loads Mesa, which is where
 *               those came from in the first place.  The software build (make drm DRM_GL=soft) needs neither
 *               Mesa nor prot_exec, but the promise list is a compile-time string shared by both and a promise
 *               that is present and unused costs nothing. */
#define PLEDGE_DRM "stdio rpath wpath cpath flock unix sendfd recvfd inet dns mcast prot_exec drm audio tty ps vminfo"

#ifdef SC_DRM
#define PLEDGE_FRONT PLEDGE_DRM
#else
#define PLEDGE_FRONT PLEDGE_FULL
#endif

/* Copy `list` into `out` with its idx'th space-separated word left out, and put that word in `dropped`.
 * Returns 0 when the list has no idx'th word, which is how the caller ends its loop. */
static int promise_without(const char *list, int idx, char *out, size_t outn, char *dropped, size_t dropn) {
    const char *p = list;
    size_t o = 0;
    int i = 0, found = 0;

    while (*p) {
        const char *word;
        size_t len;
        while (*p == ' ') p++;
        if (!*p) break;
        word = p;
        while (*p && *p != ' ') p++;
        len = (size_t)(p - word);
        if (i == idx) {
            found = 1;
            if (len >= dropn) len = dropn - 1;
            memcpy(dropped, word, len);
            dropped[len] = '\0';
        } else {
            /* Cannot happen: the longest list here is about a hundred characters and `out` is 256.  If it ever
             * does, ending the search early is the safe way to fail - the caller then exits rather than
             * pledging a list that was silently cut in half. */
            if (o + len + 2 > outn) return 0;
            if (o) out[o++] = ' ';
            memcpy(out + o, word, len);
            o += len;
        }
        i++;
    }
    out[o] = '\0';
    return found;
}

/* whether the space-separated promise list has `word` */
static int has_promise(const char *list, const char *word) {
    size_t n = strlen(word);
    for (const char *p = list; (p = strstr(p, word)) != NULL; p += n)
        if ((p == list || p[-1] == ' ') && (p[n] == ' ' || p[n] == '\0')) return 1;
    return 0;
}

/* pledge, with one concession to a list that cannot be tested from here.
 *
 * pledge(2) returns EINVAL when a word in the list is not a promise this kernel knows, and it says nothing about
 * WHICH word - so the whole call fails and, since the call is mandatory, the client does not start at all.  That
 * has happened once already: "tmppath" was a promise for nine years and was deleted from the kernel in 2026,
 * which turned every build of this client older than that into an immediate startup failure on OpenBSD 7.9.
 * Promises are added and, rarely, retired, this tree is developed on a machine that is not OpenBSD, and the list
 * is a compile-time constant - so the same thing will happen again.
 *
 * On EINVAL, therefore: try the list again with one word removed, working along it, and take the first spelling
 * the kernel accepts.  This is safe to do in a loop because a pledge that fails changes nothing (the kernel
 * parses the whole string before it applies any of it), and the first call that succeeds is the full list minus
 * exactly the one word that had to go.  It says loudly which promise it dropped, because a promise this build
 * thinks it needs and the kernel has never heard of is a thing to report, not to paper over.
 *
 * If every single-word removal still fails - two unknown promises at once - it stops, the way it always did.
 * Guessing further would mean narrowing the sandbox by trial and error, and a promise that is missing rather
 * than unknown does not fail the call: it aborts the process later, at whatever syscall needed it. */
static const char *pledge_or_reduce(const char *promises) {
    static char reduced[256];
    char dropped[32];
    int i;

    /* before the call: a thread asking sysctl kern.proc between the pledge and this would be aborted */
    util_process_memory_allow_sysctl(has_promise(promises, "ps"));
    memp_allow_vmstat(has_promise(promises, "vminfo"));   /* and vm.uvmexp, the same way */
    if (pledge(promises, NULL) == 0) return promises;
    if (errno != EINVAL)
        fatal("pledge(\"%s\") failed: %s", promises, strerror(errno));

    for (i = 0; promise_without(promises, i, reduced, sizeof reduced, dropped, sizeof dropped); i++) {
        util_process_memory_allow_sysctl(has_promise(reduced, "ps"));
        memp_allow_vmstat(has_promise(reduced, "vminfo"));
        if (pledge(reduced, NULL) == 0) {
            log_warn("sandbox: this kernel does not know the pledge promise \"%s\" - dropped it and carried on.",
                     dropped);
            log_warn("sandbox: please report that, with \"sysctl kern.version\": the promise list in "
                     "src/sandbox.c is out of date for this release.");
            return reduced;
        }
        if (errno != EINVAL)
            fatal("pledge(\"%s\") failed: %s", reduced, strerror(errno));
    }
    fatal("pledge(\"%s\") failed: %s - and no single promise in that list explains it, so more than one of them "
          "is unknown to this kernel. Compare the list against pledge(2) on this release and report it with "
          "\"sysctl kern.version\".", promises, strerror(EINVAL));
    return promises;                     /* fatal() does not come back; this is for the compiler */
}

void sandbox_lock(int headless) {
    const char *promises = headless ? PLEDGE_HEADLESS : PLEDGE_FRONT;

    if (unveil_off()) {
        log_warn("SC_NO_UNVEIL set: the filesystem is not restricted (pledge still applies)");
    } else {
        if (headless) unveil_system_paths_headless();
        else unveil_system_paths();
        if (unveil(NULL, NULL) == -1)
            fatal("unveil(NULL, NULL) failed: %s", strerror(errno));
    }
    /* Mandatory.  Carrying on unsandboxed after this fails is not an option the user asked for. */
    promises = pledge_or_reduce(promises);
    log_info("sandbox: pledge(\"%s\")%s", promises, unveil_off() ? "" : ", unveil locked");
}

void sandbox_lock_server(void) {
    const char *promises = PLEDGE_SERVER;

    if (unveil_off()) {
        log_warn("SC_NO_UNVEIL set: the filesystem is not restricted (pledge still applies)");
    } else {
        unveil_system_paths_server();
        if (unveil(NULL, NULL) == -1)
            fatal("unveil(NULL, NULL) failed: %s", strerror(errno));
    }
    promises = pledge_or_reduce(promises);
    log_info("sandbox: pledge(\"%s\")%s", promises, unveil_off() ? "" : ", unveil locked");
}

/* --fetch-assets (fetch.c): the headless client's system paths - the resolver's files, the trust store the https
 * downloads check against, /dev/urandom - and the root the caller unveiled "rwc", where every file it writes goes
 * (<file>.part, renamed into place: cpath). Its download threads need no promise of their own. */
#define PLEDGE_FETCH "stdio rpath wpath cpath inet dns"

void sandbox_lock_fetch(void) {
    const char *promises = PLEDGE_FETCH;

    if (unveil_off()) {
        log_warn("SC_NO_UNVEIL set: the filesystem is not restricted (pledge still applies)");
    } else {
        unveil_system_paths_headless();
        if (unveil(NULL, NULL) == -1)
            fatal("unveil(NULL, NULL) failed: %s", strerror(errno));
    }
    promises = pledge_or_reduce(promises);
    log_info("sandbox: pledge(\"%s\")%s", promises, unveil_off() ? "" : ", unveil locked");
}

#endif /* __OpenBSD__ */
