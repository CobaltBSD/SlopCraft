/* sandbox.h - OpenBSD unveil(2) + pledge(2).  Every function here is a no-op on every other system.
 *
 * The order is fixed by the kernel: unveil the paths the process will still need, then unveil(NULL, NULL) to lock
 * the view, then pledge.  Both of the last two are done by sandbox_lock(), which does not return if either fails -
 * the sandbox is not best effort.  Call it once the window, the GL context and the audio device are open and the
 * run-time paths (--root, --gamedir, --screenshot) have been resolved.
 *
 * Usage, from main:
 *     sandbox_unveil(root,     "r");     the read-only game data
 *     sandbox_unveil(game_dir, "rwc");   saves, options.txt, screenshots
 *     sandbox_lock(plat_is_headless());
 */
#ifndef SC_SANDBOX_H
#define SC_SANDBOX_H

/* Add one path to the view.  perms is unveil(2)'s: "r", "w", "c", "x" in any combination.  A path that is not
 * there yet is skipped rather than being an error (unveil fails with ENOENT), so unveil a directory the game
 * creates itself only after creating it - sandbox_unveil_dir does exactly that. */
void sandbox_unveil(const char *path, const char *perms);

/* mkdir -p the directory, then unveil it "rwc".  For <gamedir> and the like, which need not exist before the
 * first run but must be writable after it. */
void sandbox_unveil_dir(const char *path);

/* Unveil the directory holding `file` (the file itself need not exist yet) with "rwc" - for --screenshot. */
void sandbox_unveil_parent(const char *file);

/* Add the paths the system libraries need, lock the view and pledge.  headless selects the much smaller promise
 * set of the no-window build.  Never returns if unveil(NULL, NULL) or pledge(2) fails. */
void sandbox_lock(int headless);

/* The same for the dedicated server (server_main.c), with its own system paths and promises (src/sandbox.c
 * PLEDGE_SERVER): call it once the world is open and the port, RCON and query are bound, after unveiling the
 * install root "r" and the server directory and the world directory with sandbox_unveil_dir. */
void sandbox_lock_server(void);

/* The same for --fetch-assets (fetch.c), which exits before the game's own lock: call it after unveiling the root
 * with sandbox_unveil_dir. Files under the root, the network, and the resolver's files and the trust store. */
void sandbox_lock_fetch(void);

#endif
