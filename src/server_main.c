/* server_main.c - DedicatedServer: main(), the console and the 20 Hz tick loop of build/slopcraft-server.
 *
 * Only compiled into the dedicated server build (-DSC_SERVER, which also takes main() out of game.c); in every
 * other build this file is empty.  What the server does is the shape of net.minecraft.server.MinecraftServer.run:
 *
 *   startup     read the registries and the resources, then server_start_dedicated (server_net.c): eula.txt,
 *               server.properties, ops.json / whitelist.json / banned-players.json / banned-ips.json, the world
 *               named by level-name, the spawn chunks and the listening socket.
 *   the loop    an elapsed-milliseconds accumulator with 50 ms per tick, at most 2000 ms of backlog (anything
 *               past that is dropped with "Can't keep up!", at most one warning every 15 s), and a sleep of
 *               max(1, 50 - carried) between passes, which is exactly what MinecraftServer.run does.
 *   the console a thread reading stdin, as vanilla's "Server console handler" does, into a queue the tick loop
 *               drains between ticks (DedicatedServer.executePendingCommands).  Each line runs through
 *               commands.c as MinecraftServer itself: op level 4, output to the log.
 *   shutdown    SIGINT / SIGTERM or /stop set the stop flag; the loop leaves the current tick, saves every world
 *               and every player, closes the socket and exits 0.  The handler only sets a flag - saving a world
 *               from a signal handler is not something to do.
 *
 * The audio, window and GL stand-ins this build links instead of a front end are in server_headless.c. */
#ifdef SC_SERVER

#include "portal.h"
#include "server_internal.h"
#include "commands.h"
#include "game.h"
#include "world.h"
#include "assets.h"
#include "gui.h"
#include "util.h"
#include "mods.h"   /* [luaent] the Lua mods */
#include "sandbox.h"
#include "fetch.h"   /* --fetch-assets */
#include <signal.h>
#include <time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ the console thread
 * One producer (the reader thread) and one consumer (the tick loop), so a ring with a volatile write index and a
 * read index owned by the consumer is enough; no mutex is needed and none is available in this build. */
#define CONSOLE_QUEUE 64
#define CONSOLE_LINE 1024
static char g_console[CONSOLE_QUEUE][CONSOLE_LINE];
static volatile int g_console_head;       /* written by the reader */
static int g_console_tail;                /* read by the tick loop */
static volatile int g_console_eof;
static volatile int g_stop_requested;

static void console_thread(void *arg) {
    (void)arg;
    char line[CONSOLE_LINE];
    while (!g_stop_requested && fgets(line, sizeof line, stdin)) {
        size_t n = strlen(line);
        while (n && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
        if (!n) continue;
        int head = g_console_head;
        int next = (head + 1) % CONSOLE_QUEUE;
        if (next == g_console_tail) continue;          /* the loop is behind; drop rather than block */
        snprintf(g_console[head], CONSOLE_LINE, "%s", line);
        g_console_head = next;
    }
    g_console_eof = 1;
}

/* DedicatedServer.executePendingCommands */
static void drain_console(void) {
    while (g_console_tail != g_console_head) {
        char line[CONSOLE_LINE];
        snprintf(line, sizeof line, "%s", g_console[g_console_tail]);
        g_console_tail = (g_console_tail + 1) % CONSOLE_QUEUE;
        sv_console_command(line);
    }
}

/* ------------------------------------------------------------------ signals
 * Ctrl-C has to leave the world saved, so the handler does one thing: set the flag the tick loop reads. The loop
 * then finishes its tick and shuts down properly. Writing a region file from a signal handler is not something
 * to do, and vanilla's shutdown hook does not either.
 *
 * On Windows, signal(SIGINT) alone is not enough: the console sends CTRL_C_EVENT / CTRL_CLOSE_EVENT, the CRT
 * turns only the first of those into SIGINT, and CTRL_CLOSE_EVENT gives the process a few seconds before it is
 * killed. A console control handler catches all of them - Ctrl-C, Ctrl-Break, the window's close button, logoff
 * and shutdown - and returning TRUE keeps the default "terminate now" handler from running, which is what gives
 * the loop its chance to save. */
static void on_signal(int sig) {
    (void)sig;
    g_stop_requested = 1;
}

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

static BOOL WINAPI console_ctrl_handler(DWORD type) {
    switch (type) {
    case CTRL_C_EVENT: case CTRL_BREAK_EVENT: case CTRL_CLOSE_EVENT:
    case CTRL_LOGOFF_EVENT: case CTRL_SHUTDOWN_EVENT:
        g_stop_requested = 1;
        /* CTRL_CLOSE / LOGOFF / SHUTDOWN kill the process when the handler returns, so wait for the loop to
         * finish saving rather than returning into the reaper. Windows allows a few seconds for this. */
        if (type != CTRL_C_EVENT && type != CTRL_BREAK_EVENT)
            for (int i = 0; i < 100 && g_server.running; i++) Sleep(50);
        return TRUE;
    default:
        return FALSE;
    }
}
#endif

static void install_signal_handlers(void) {
    signal(SIGINT, on_signal);
#ifdef SIGTERM
    signal(SIGTERM, on_signal);
#endif
#ifdef _WIN32
    /* A process started with CREATE_NEW_PROCESS_GROUP - which is how a shell backgrounds a job - has Ctrl-C
     * disabled until it asks for it back. Ask for it back, then install the handler. */
    SetConsoleCtrlHandler(NULL, FALSE);
    SetConsoleCtrlHandler(console_ctrl_handler, TRUE);
#endif
}

/* ------------------------------------------------------------------ usage */
static const char *prog_of(const char *argv0) {
    const char *p = argv0, *s;
    for (s = argv0; *s; s++) if (*s == '/' || *s == '\\') p = s + 1;
    return p[0] ? p : "slopcraft-server";
}

static void print_usage(const char *prog) {
    printf("SlopCraft dedicated server %s - Minecraft 1.12.2 (protocol 340), offline mode only.\n\n", SLOPCRAFT_BUILD);
    printf("Usage: %s [options]\n\n", prog);
    printf("  -d, --dir <dir>     the server directory: server.properties, eula.txt, ops.json, the world\n");
    printf("                      and the rest live here (default: the current directory)\n");
    printf("      --root <dir>    where resources/ and assets/ are (default: the first of ., .., ../..,\n");
    printf("                      the executable's directory and its parent that has them)\n");
    printf("  -p, --port <n>      listen on this port instead of the one in server.properties\n");
    printf("  -w, --world <name>  use this level-name instead of the one in server.properties\n");
    printf("      --nogui         accepted and ignored; there is no server GUI\n");
    printf("      --demo          a demo server (the demo world, and every player in demo mode)\n");
    printf("      --bonusChest    a new world gets the bonus chest\n");
    printf("      --singleplayer <name>  the server's owner (MinecraftServer.setServerOwner)\n");
    printf("      --universe <dir>       the folder the world is in (default: the server directory)\n");
    printf("      --no-mods       do not load the Lua mods in <dir>/mods\n");
    printf("      --fetch-assets  download the game files the server reads from Mojang's servers into the\n");
    printf("                      root, each checked against its SHA-1, then exit; needed once\n");
    printf("  -h, --help          this text\n");
    printf("  -V, --version\n\n");
    printf("server.properties is written with the defaults on the first run.  online-mode must be false:\n");
    printf("there is no Mojang authentication, so players are identified by name only.  Operators, the\n");
    printf("whitelist and the ban lists are ops.json, whitelist.json, banned-players.json and\n");
    printf("banned-ips.json, in vanilla's format.  Type \"help\" at the console for the command list,\n");
    printf("\"stop\" to shut down; Ctrl-C does the same and saves the world.  See slopcraft(6).\n");
}

/* ------------------------------------------------------------------ main */
int main(int argc, char **argv) {
    Game *g = &g_game;
    /* the dedicated server has one thread and this is it (util.h: SC_THREADGUARD) */
    thread_guard_set_client();
    thread_priority_main();        /* util.h: above the workers (Windows) */
    /* Math.random's new Random(): seedUniquifier ^ System.nanoTime */
    java_math_random_seed((int64_t)(UINT64_C(8682522807148012) * UINT64_C(1181783497276652981)) ^ (int64_t)clock() ^
                          (int64_t)time(NULL) * 1000000007LL);
    memset(g, 0, sizeof *g);
    const char *dir_arg = NULL, *root_arg = NULL, *world_arg = NULL;
    int fetch = 0;                 /* --fetch-assets */
    int port_arg = -1;
    const char *prog = prog_of(argv[0]);
    for (int i = 1; i < argc; i++) {
        if ((!strcmp(argv[i], "--dir") || !strcmp(argv[i], "-d")) && i + 1 < argc) dir_arg = argv[++i];
        else if (!strcmp(argv[i], "--gamedir") && i + 1 < argc) dir_arg = argv[++i];   /* the client's spelling */
        else if (!strcmp(argv[i], "--root") && i + 1 < argc) root_arg = argv[++i];
        else if ((!strcmp(argv[i], "--port") || !strcmp(argv[i], "-p")) && i + 1 < argc) port_arg = atoi(argv[++i]);
        else if ((!strcmp(argv[i], "--world") || !strcmp(argv[i], "-w")) && i + 1 < argc) world_arg = argv[++i];
        else if (!strcmp(argv[i], "--nogui") || !strcmp(argv[i], "nogui")) continue;
        /* MinecraftServer.main's other options */
        else if (!strcmp(argv[i], "--demo")) server_set_demo(1);                 /* setDemo(true) */
        else if (!strcmp(argv[i], "--bonusChest")) server_set_bonus_chest(1);    /* canCreateBonusChest(true) */
        else if (!strcmp(argv[i], "--singleplayer") && i + 1 < argc) server_set_owner(argv[++i]);   /* setServerOwner */
        else if (!strcmp(argv[i], "--universe") && i + 1 < argc) server_set_universe(argv[++i]);    /* the worlds' folder */
        else if (!strcmp(argv[i], "--no-mods")) mods_disable();
        else if (!strcmp(argv[i], "--fetch-assets")) fetch = 1;   /* as the client: the game files, then exit */
        else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) { print_usage(prog); return 0; }
        else if (!strcmp(argv[i], "--version") || !strcmp(argv[i], "-V")) {
            printf("SlopCraft server %s %dbit\n", SLOPCRAFT_BUILD, (int)(sizeof(void *) * 8));
            return 0;
        } else {
            fprintf(stderr, "%s: unknown option '%s'\n", prog, argv[i]);
            fprintf(stderr, "Try '%s --help' for the list of options.\n", prog);
            return 2;
        }
    }
    if (root_arg) snprintf(g->root, sizeof g->root, "%s", root_arg);
    else game_find_root(g->root, sizeof g->root, argv[0]);
    if (fetch) {
        sandbox_unveil_dir(g->root);
        sandbox_lock_fetch();
        return fetch_game_files(g->root, 0) ? 0 : 1;
    }
    snprintf(g->game_dir, sizeof g->game_dir, "%s", dir_arg ? dir_arg : ".");

    sv_log("Starting minecraft server version 1.12.2");
    sv_log("Loading properties from %s", g->game_dir);
    /* [luaent] the Lua mods, as the client loads them (game.c): they register their blocks, items and mobs before
     * blocks_init / item_init make them, so a dedicated server has the same registries - and the same block ids - as
     * a SlopCraft client with the same mods; their "ready" runs once the resources are read */
    mods_init(g->game_dir);
    blocks_init();
    item_init();
    portal_init();          /* portal.h: a save's portals are read as its worlds open */
    /* the server needs the loot tables, the recipes and the language file, which all live in resources/ */
    /* missing: at a terminal the server offers to download them now and goes on (fetch.c fetch_offer_text - a
     * question on stderr, "y" on stdin, nothing downloaded otherwise); started by a service or a script, with
     * nobody to ask, it ends as it always did. OpenBSD: this is before sandbox_lock_server, so the download has
     * the network, the trust store and a writable root while nothing is locked yet, and has ended - its threads
     * too - when the lock below makes the root read-only and drops what only a download needs. */
    if (!assets_init(g->root) && !(fetch_offer_text(g->root) && assets_init(g->root))) {
        fprintf(stderr, "%s: no default resources under %s/resources - download them once with\n", prog, g->root);
        fprintf(stderr, "    %s --fetch-assets\n", prog);
        return 1;
    }
    assets_set_game_dir(g->game_dir);   /* as the client: the assets' game directory is the server directory */
    i18n_load("en_us");
    commands_init();
    sv_commands_register();
    mods_start(g);   /* [luaent] the Lua mods' "ready" */

    char err[512] = "";
    /* --world and --port override level-name and server-port for this run; the file keeps what it said */
    int started = server_start_dedicated(g, g->game_dir, world_arg, port_arg, err, sizeof err);
    if (started == -2) return 0;       /* eula.txt not accepted: MinecraftServer.main just returns */
    if (started != 0) {
        sv_warn("Failed to start the server: %s", err);
        return 1;
    }
    /* OpenBSD: restrict the process now that the world is open and the game port, RCON and query are bound (a no-op
     * elsewhere; the promises and the system paths are in src/sandbox.c). What the server still touches is the
     * install root's resources/ and assets/ (read), and the server directory - server.properties, the JSON lists,
     * usercache.json, mods/, crash-reports/ - and the world, which --universe can put outside it (read, write,
     * create). */
    sandbox_unveil(g->root, "r");
    sandbox_unveil_dir(g->game_dir);
    sandbox_unveil_dir(g_server.world_dir);
    sandbox_lock_server();
    install_signal_handlers();
    NetThread *console = net_thread_start(console_thread, NULL);

    /* MinecraftServer.run's clock */
    int64_t last = util_wall_millis(), carried = 0, last_warning = 0;
    while (!g_stop_requested && !g_server.stopping) {
        int64_t now = util_wall_millis();
        sv_watchdog_mark(now);
        int64_t elapsed = now - last;
        if (elapsed > 2000 && last - last_warning >= 15000) {
            sv_warn("Can't keep up! Did the system time change, or is the server overloaded? Running %lldms behind, skipping %lld tick(s)",
                    (long long)elapsed, (long long)(elapsed / 50));
            elapsed = 2000;
            last_warning = last;
        }
        if (elapsed < 0) { sv_warn("Time ran backwards! Did the system time change?"); elapsed = 0; }
        carried += elapsed;
        last = now;
        if (server_all_players_asleep(g->world)) {
            server_dedicated_tick(g);
            carried = 0;
        } else {
            while (carried > 50) { carried -= 50; server_dedicated_tick(g); }
        }
        drain_console();
        sv_remote_poll();                 /* RCON commands and query requests, between ticks like the console */
        int64_t sleep_ms = 50 - carried;
        net_sleep_ms((int)(sleep_ms < 1 ? 1 : sleep_ms));
    }

    int exit_code = sv_watchdog_tripped() ? 1 : 0;   /* ServerHangWatchdog's System.exit(1) */
    sv_remote_stop();
    sv_lan_stop();
    /* MinecraftServer.stopServer: kicks everyone (saving their playerdata), closes the socket, and saves and
     * closes every world the server owns - which for the dedicated server is all of them, so g->world is cleared
     * by it and there is nothing left to do here. */
    server_stop();
    g_stop_requested = 1;
    /* the console thread is blocked in fgets; it is a daemon in vanilla too, so it is left to the exit rather
     * than joined (a join would wait for a line that may never come) */
    if (console) net_thread_detach(console);
    return exit_code;
}

#else
typedef int sc_server_main_not_in_this_build;   /* a translation unit needs at least one declaration */
#endif
