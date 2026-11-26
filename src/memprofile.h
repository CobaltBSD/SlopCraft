/* memprofile.h - the memory profile: how much of the machine's spare memory the client may spend to go faster
 * (the manual's performance chapter, "The memory profile", has the design and the measurements).
 *
 * Three settings. BALANCED is the default and is the client exactly as it was before the setting existed: every
 * accessor below answers what the engine did then, so nothing changes for a player who never chooses. HIGH keeps
 * work it has already done and does work early - the section meshes of every direction the camera could turn to,
 * the meshes of every column the session has left, every sound decoded before its first play - in whatever memory
 * the machine has free, and gives it back when the machine has less (memp_cache_room). LOW gives back what it can
 * do without, at some cost in time: decoded sounds past a small cache, the allocator's free memory, handed back to
 * the system, and the CPU copies of uploaded section meshes even where UltraFPS's Mesh Copies: Keep would hold them
 * (every setting drops them otherwise since the memory round: render_chunks.c, mesh_drop_cpu).
 *
 * What no setting may change: what is saved, what is generated, what the server simulates, and what is drawn once
 * the world has loaded. Every cache here is of something the engine makes again bit for bit (a mesh, a decoded
 * sound), and every saving drops something that is made again on demand. The difference a player can see is how
 * soon: a turn or a return to a place that is already meshed in HIGH, a little more meshing and a slower first
 * play of a sound in LOW.
 *
 * The profile is SlopCraft's own option: options.txt line slopcraftMemoryProfile:low|balanced|high (written only
 * when it is not balanced, so an untouched options.txt stays the file vanilla writes; vanilla drops the line), the
 * Memory button of Video Settings' SlopCraft / UltraFPS screen, and --memory-profile for one run. SC_MEMORY_PROFILE
 * in the environment overrides all three, for the test suites. No GL, no GUI and no world here, so the dedicated
 * server and the unit tests link it as they link ultrafps.c. */
#ifndef SC_MEMPROFILE_H
#define SC_MEMPROFILE_H

enum { MEMP_LOW = 0, MEMP_BALANCED = 1, MEMP_HIGH = 2, MEMP_COUNT };

/* the profile in force: SC_MEMORY_PROFILE, else --memory-profile, else what memp_set last chose (options.txt) */
int  memp_get(void);
/* the player's choice (options.txt, the settings screen): takes effect at once unless the flag or the environment
 * overrides it; returns the profile now in force */
int  memp_set(int profile);
/* --memory-profile: this run only, never written to options.txt (-1 clears it: the settings screen does, so that a
 * choice made in the game replaces the command line's for the rest of the run) */
void memp_set_override(int profile);
/* "low" / "balanced" / "high" (options.txt and the flag), -1 for anything else; and back */
int  memp_parse(const char *name);
const char *memp_name(int profile);
/* the settings screen's caption for the value: "Low", "Balanced", "High" */
const char *memp_label(int profile);

/* ---- what the engine reads (each is the balanced value whenever the profile is balanced) ---- */
/* render_chunks.c: keep the CPU copy of an opaque section mesh after it is in its region's vertex buffer (LOW: 0) */
int  memp_keep_mesh_copies(void);
/* render_chunks.c: mesh the sections a turn of the camera would bring into view, once the view itself is done
 * (HIGH), as far as memp_cache_room lets the section meshes grow */
int  memp_mesh_prefetch(void);
/* render_chunks.c: columns that leave the view keep their meshes for a return, for as long as memp_cache_room lets
 * them (HIGH; elsewhere they are freed at once) */
int  memp_park_columns(void);

/* ---- HIGH's budget: the memory the machine has free now, not a share fixed in advance ----
 * Unused memory is wasted memory, so HIGH's caches are not given sizes: they grow while the system says it has
 * memory to spare beyond a margin, and give it back - oldest first - when it says it has less, whatever took it
 * (another program, the JVM of the Forge layer, the client's own chunks). One slot per cache, so that what a cache
 * added since the system was last asked counts against it at once rather than 200 ms later. */
enum { MEMP_CACHE_MESHES, MEMP_CACHE_SOUNDS, MEMP_CACHE_COUNT };
/* What the cache holding `own` bytes may do now: grow by up to the answer (> 0), give back the answer's magnitude
 * (< 0), or neither (0, also in every profile but HIGH). The cache's owner thread only, one thread per slot. */
long long memp_cache_room(int cache, long long own);
/* the machine's physical memory, bytes (4 GB when the system cannot say) */
long long memp_phys_bytes(void);
/* the memory the system could hand out now without paging anything in its place - Windows' ullAvailPhys, Linux's
 * MemAvailable, OpenBSD's free and inactive pages - in bytes, or -1 when it cannot be asked (memp_cache_room then
 * falls back on a share of physical memory). Asked at most every 200 ms; thread-safe. */
long long memp_avail_bytes(void);
/* the floor HIGH leaves free for everything else on the machine: a sixteenth of physical memory, 512 MB to 2 GB, or
 * SC_MEMORY_MARGIN megabytes from the environment (for trying the profile under pressure) */
long long memp_margin_bytes(void);
/* sandbox.c (OpenBSD): whether the promise list about to be pledged has "vminfo". vm.uvmexp is what says how much
 * memory is free there, and asking it without the promise is not an error return but a SIGABRT, so it is only
 * asked when this says so (as util.c's kern.proc is) */
void memp_allow_vmstat(int allowed);

/* sound.c: decode every sound of the registry ahead of its first play, as far as memp_cache_room lets the decoded
 * sounds grow (HIGH) */
int  memp_sound_decode_ahead(void);
/* sound.c: decoded sounds kept, in bytes (0 = all of them, vanilla's paulscode buffer map) */
long long memp_sound_cache_bytes(void);
/* hand the allocator's free memory back to the system after large frees (LOW) */
int  memp_trim_heap(void);
/* the trim itself: _heapmin / malloc_trim where the C library has one, nothing elsewhere (OpenBSD's malloc unmaps
 * freed pages on its own) */
void memp_heap_trim_now(void);
/* memp_heap_trim_now, at most once every few seconds, when LOW asks for it: for the callers that free a lot at once
 * (a row of columns leaving the view, a world closing). Thread-safe. */
void memp_heap_trim_soon(void);

#endif
