# SlopCraft - Minecraft 1.12.2 client in C99.
#
# Strictly POSIX make (POSIX.1-2017): no conditionals, no wildcards, no $(shell), no GNU-only functions, no pattern
# rules, no $^, no :=, ?= or += and no make -C, so OpenBSD's make builds it as happily as GNU make does. POSIX make
# cannot pick the front end itself - but a target's recipe is plain shell, so the default target looks at uname,
# works out the front end, and re-runs make on the plain "exe" target with the macros set. There is nothing to run
# before make and no configure step.
#
# Which makes: GNU make 3.81 or newer, the BSD makes, and any make that follows the standard. That last one is
# tested, not assumed: the whole build (every target below that this system can build, java/Makefile and
# docs/manual/Makefile included) runs under pdpmake, a make that implements POSIX and nothing else, in its
# strictest mode - PDPMAKE_POSIXLY_CORRECT set and PDPMAKE_PRAGMAS="posix_2017 target_name". target_name is the
# one thing used here beyond POSIX.1-2017, and no make has ever refused it: 2017 only promises target names made
# of letters, digits, "." and "_", so src/world.o and server-check need it, and POSIX.1-2024 allows "/" and "-".
# What a strict make means for the recipes: each line runs under sh -e, macros come before the target on a make
# command line, and a "#" in a command line starts a comment. There is no .POSIX line, because it would also
# change GNU make's own defaults; nothing here depends on them either way.
#
#   make                 build for this system: Windows, Linux, FreeBSD, OpenBSD or NetBSD
#   make -j8             the same with eight jobs; plain make already runs one job per CPU when the make has -j.
#                        -j is POSIX.1-2024, not 2017: a make without it (pdpmake in 2017 mode) builds one job at
#                        a time, and "make -j1" asks any make for that
#   make windows         build one front end and skip the detection: WGL + waveOut
#   make linux           Xlib + GLX + ALSA                         (make freebsd: the same, from /usr/local)
#   make openbsd         Xlib + GLX + sndio                        (make netbsd: the same, from /usr/pkg)
#   make headless        build/slopcraft-headless: no window system and no GL at all (see below)
#   make server          build/slopcraft-server: the standalone (dedicated) server - no window system, no GL
#                        and no audio backend at all (see below); make server-check proves it from the imports
#   make tty             build/slopcraft-tty: no window system either, but a picture - drawn through EGL on a
#                        Mesa (see below), through src/gl_soft.c where there is no EGL, and put on a terminal as
#                        ANSI colour through stdout; the keyboard and the mouse come through stdin
#   make forge           the same client with the optional Forge compatibility layer compiled in, plus the Java
#                        half beside it, and an error rather than a client without it when there is no JDK. A
#                        plain "make" already builds the layer in when it finds a JDK (see FORGE_PROBE below),
#                        so this is the form to use when the layer is required, or to rebuild the Java half
#                        after changing it. Needs a JDK for jni.h and for javac; see docs/manual/ch/19-forge.tex
#                        for what the layer does and, more to the point, what it does not do.
#   make release         the same client built for speed: -O3 and link-time optimisation (RELEASE_CFLAGS below).
#                        The results are the same as a plain build's - nothing in it relaxes floating point -
#                        only sooner: see "release and profile-guided builds" below and the manual's ch. 16
#   make pgo             release plus profile-guided optimisation: builds an instrumented client, plays
#                        tests/scripts/pgo.txt in it off-screen, and builds again from the profile it wrote.
#                        Needs clang with llvm-profdata, or gcc; and a display for the training run
#   make drm             build/slopcraft-drm: Linux or OpenBSD on a bare console - DRM/KMS mode setting,
#                        no X server and no terminal; hardware through GBM + EGL when Mesa is installed
#                        and software through gl_soft.c on DRM dumb buffers when it is not (see below)
#   make example-mods    copy the example mods into a game directory so the next run loads them: every Lua
#                        mod in docs/examples/mods and, when a build with a JDK has produced it, the example
#                        Forge mod build/testmods/hellomod.jar. GAMEDIR= picks the directory
#   make install         Unix: $(PREFIX)/bin/slopcraft and $(PREFIX)/share/man/man6/slopcraft.6 (see below)
#   make uninstall       removes those two files again
#   make check           the test suites (tests/run.sh) against the objects the last build left; SUITES= picks
#                        some. Builds nothing of the client: "make" (and "make testworlds" once) first
#   make clean
#   make testworlds      build/testgame: the worlds the headless tests open (tests/testworlds.h says what they
#                        are). Run it once after a fresh checkout and after cleaning build/; not part of all
#   make docs            the LaTeX manual, docs/manual/manual.pdf (needs latexmk or pdflatex; not part of all)
#
# Windows: make itself has to be installed once (GNU make 3.81 or newer, e.g. "winget install ezwinports.make");
# see the manual's ch. 2 (docs/manual/ch/02-building.tex). The compiler is not: the recipe puts the bundled
# tools/llvm-mingw-*/bin on PATH when that directory is present, and falls back to a clang or gcc already on PATH
# when it is not.
#
# The macros. Every one of them can be overridden on the command line and is then passed through to the second
# make untouched; the ones left at the defaults below are the ones the detection fills in.
#
#   CC             the compiler (cc, which Windows replaces with clang or gcc when there is no cc on PATH)
#   CFLAGS         warnings, optimisation, -Isrc; not platform specific
#   PLATFORM_OBJ   src/platform_x11.o, src/platform_win32.o, "src/platform_headless.o src/gl_null.o" or
#                  "src/platform_tty.o src/gl_egl.o" ("... src/gl_soft.o" with no EGL), or the DRM set
#   AUDIO_OBJ      src/audio_sndio.o, src/audio_alsa.o or src/audio_win32.o
#   PLATFORM_LIBS  the link libraries and -L paths for that combination
#   OSFLAGS        extra compiler flags: include paths, feature-test macros
#   EXE            the executable (build/slopcraft; Windows appends .exe when the name has no suffix)
#   LIBFLAGS       the -I for the required system libraries; empty means "look for them"
#   LIBLIBS        their link flags; empty means the same
#   LDEXTRA        extra flags for the link line, appended last; empty (see below)
#   RES_OBJ        Windows only: the resource object carrying the executable's icon (see below)
#   WINDRES        the resource compiler that builds it
#   PREFIX         where make install puts things (/usr/local); DESTDIR stages it elsewhere
#
# Four modules - the DEFLATE codec, the RSA half of the login crypto, the PNG codec and the Ogg Vorbis decoder -
# are built on zlib, OpenSSL/LibreSSL, libpng and libogg/libvorbis. All four are required and none of them is
# vendored: the REQUIRE fragment below looks for them and stops the build with instructions when one is missing.
# On Windows "make deps" fetches and builds them into tools/deps/{include,lib} once, and the build looks there.
#
# Two more are optional and only make it faster - the "optimized third-party libraries" of docs/DESIGN.md:
# libdeflate (every inflate, and the network's deflate) and libspng on zlib-ng (PNG decoding). "make fastlibs"
# builds them from the sources under tools/deps/src into build/deps; the REQUIRE fragment looks there and nowhere
# else, and a tree without build/deps builds exactly as before. See the FASTLIBS notes below and docs/manual
# ch. 16 for what each one measured (and why mimalloc, measured beside them, is not among them).
#
# LuaJIT is a fifth, and the only optional one: it is the runtime behind the Lua modding API (src/mods.c, and
# chapter 19 of the manual). When the probe finds it the build defines SC_HAVE_LUA and mods load; when it does
# not, the build says so once and carries on, and the client is exactly the client it was - mods_init finds no
# runtime and every mod hook stays inert. Optional rather than required because LuaJIT is not packaged
# everywhere, has no port for every architecture this tree targets, and nothing in vanilla behaviour needs it.
#
#   make CC=gcc                                             build with gcc instead
#   make AUDIO_OBJ=src/audio_alsa.o \
#        PLATFORM_LIBS='-lX11 -lGL -lm -lpthread -lasound'  force ALSA (AUDIO=alsa make does the same)
#   make exe CC=clang PLATFORM_OBJ=src/platform_win32.o AUDIO_OBJ=src/audio_win32.o \
#        PLATFORM_LIBS='-lopengl32 -lgdi32 -luser32 -lwinmm -lws2_32' OSFLAGS= EXE=build/slopcraft.exe
#                                                           "exe" is the plain target: no detection, no recursion
#
# Objects are built beside their sources, which is the only object layout POSIX inference rules can produce.
# The headless tests are not built here; each one carries its own build command in its header comment.

CC = cc
# -ffp-contract=off: no a*b+c fused into one FMA behind the code's back (RELEASE_CFLAGS below says why), so that
# these flags with a -march added cannot move worldgen off vanilla's numbers, or a SIMD path off its portable one.
# -Wmissing-prototypes: a function another file calls has its one prototype in the defining module's header (and
# everything else is static), so a caller and the definition can never disagree about a signature unnoticed
CFLAGS = -O2 -g -std=c99 -Wall -Wextra -Wno-unused-parameter -Wmissing-prototypes -Isrc -ffp-contract=off

# The front end. Empty means "the platform target works it out", so an override is never silently overruled.
PLATFORM_OBJ =
AUDIO_OBJ =
PLATFORM_LIBS =
OSFLAGS =
EXE = build/slopcraft

# The required system libraries: zlib, OpenSSL/LibreSSL, libpng, libogg/libvorbis. Empty means "look for them" -
# see the REQUIRE fragment further down for what that means. Setting either of these skips the search entirely and
# uses exactly what is given.
LIBFLAGS =
LIBLIBS =

# The TLS client behind https:// resource pack downloads (src/tls/net_tls.c, on libssl). It is linked into every
# program this Makefile builds, but kept out of OBJS - and out of src/*.o - so the unit tests, which link those,
# need no libssl and simply have no https.
TLS_OBJ = src/tls/net_tls.o

# Extra flags for the link line, appended after everything else. Empty, and a command-line macro reaches the second
# make through MAKEFLAGS like any other, so "make openbsd LDEXTRA=..." works on every front end without each target
# having to pass it on. It exists for one thing:
#
#   make openbsd LDEXTRA=-Wl,-z,nobtcfi
#
# which sets OpenBSD's PT_OPENBSD_NOBTCFI program header and turns branch-target control-flow integrity off for the
# whole process - IBT on amd64, BTI on arm64. It is the last resort for a LuaJIT with no landing pads in it. The
# search for LuaJIT below adds it by itself on OpenBSD when, and only when, the LuaJIT it found dies when run
# without it (tools/gen/luacheck.sh), because with such a LuaJIT no Lua mod can run at all; it says so when it
# does, and "pkg_add -u luajit" (a LuaJIT with landing pads) makes it unnecessary. Read the BTCFI section of
# docs/manual/ch/02-building.tex. LIBLIBS given on the command line skips that search, and with it this choice.
LDEXTRA =

# Windows only: the resource object carrying the executable's icon. Empty by default, so nothing below that builds
# it is ever reached; the windows target sets it when tools/gen/mkicon.sh finds vanilla's icons in the asset index
# (they are Mojang's and not in the repository, so the .ico is generated into build/ from the player's own assets).
RES_OBJ =
WINDRES = windres

# The bundled Windows toolchain. Prepended to PATH by the windows target when it is unpacked there.
WIN_TOOLCHAIN = tools/llvm-mingw-20260908-ucrt-x86_64/bin

# The optional Forge compatibility layer. Empty here, and filled in by one of two things: "make forge", which
# requires a JDK and stops when there is none, or the FORGE_PROBE fragment further down, which looks for one and
# builds the layer in when it finds it. Without -DFORGE, src/forge.h is empty inline functions and the client
# contains none of the layer. Setting either of these on the command line skips the probe and is used verbatim.
FORGE_OBJ =
FORGE_FLAGS =

OBJS = \
	src/advancements.o \
	src/anvil_convert.o \
	src/assets.o \
	src/biome_colors.o \
	src/block.o \
	src/block_patterns.o \
	src/blocks_all.o \
	src/blocks_containers.o \
	src/blocks_liquids.o \
	src/blocks_plants.o \
	src/blocks_redstone.o \
	src/blocks_shapes.o \
	src/blocks_terrain.o \
	src/combat.o \
	src/commands.o \
	src/compress.o \
	src/cpu.o \
	src/crafting.o \
	src/datafix.o \
	src/dimension.o \
	src/dispense.o \
	src/dragon_fight.o \
	src/end_gateway.o \
	src/entity.o \
	src/entity_ai.o \
	src/entity_living.o \
	src/entity_net.o \
	src/entity_types.o \
	src/explosion.o \
	src/game.o \
	src/gen.o \
	src/gen_biome.o \
	src/gen_carvers.o \
	src/gen_end.o \
	src/gen_features.o \
	src/gen_flat.o \
	src/gen_hell.o \
	src/gen_layer.o \
	src/gen_noise.o \
	src/gen_overworld.o \
	src/gen_pool.o \
	src/gen_structures.o \
	src/glue.o \
	src/gui.o \
	src/gui_advancements.o \
	src/gui_bidi.o \
	src/gui_book.o \
	src/gui_chat.o \
	src/gui_command.o \
	src/gui_containers.o \
	src/gui_credits.o \
	src/gui_customize.o \
	src/gui_enchant.o \
	src/gui_entity.o \
	src/gui_inventory.o \
	src/gui_menus.o \
	src/gui_multiplayer.o \
	src/gui_options.o \
	src/gui_recipebook.o \
	src/gui_resourcepacks.o \
	src/gui_sign.o \
	src/gui_spectator.o \
	src/gui_splash.o \
	src/gui_subtitle.o \
	src/gui_ultrafps.o \
	src/gui_sysinfo.o \
	src/item.o \
	src/item_models.o \
	src/item_props.o \
	src/item_use.o \
	src/json.o \
	src/leash.o \
	src/loot.o \
	src/maps.o \
	src/mathx.o \
	src/mobs_hostile.o \
	src/mobs_hostile2.o \
	src/mobs_misc.o \
	src/mobs_passive.o \
	src/mobs_passive2.o \
	src/mod_lua.o \
	src/mod_lua_ext.o \
	src/mod_lua_ent.o \
	src/mod_lua_mob.o \
	src/mod_lua_reg.o \
	src/mod_lua_sys.o \
	src/mod_lua_fluid.o \
	src/mod_lua_gui.o \
	src/mod_lua_struct.o \
	src/mods.o \
	src/mods_net.o \
	src/mods_tiles.o \
	src/mods_blocks.o \
	src/mods_models.o \
	src/mods_draw.o \
	src/mods_reg.o \
	src/model.o \
	src/model_entity.o \
	src/model_entity_hostile.o \
	src/model_entity_misc.o \
	src/model_entity_passive.o \
	src/model_entity_tile.o \
	src/narrator.o \
	src/nbt.o \
	src/net_client.o \
	src/net_crypto.o \
	src/net_dns.o \
	src/net_gui.o \
	src/net_http.o \
	src/net_lan.o \
	src/net_play.o \
	src/net_fml.o \
	src/server_fml.o \
	src/net_protocol.o \
	src/net_socket.o \
	src/options.o \
	src/particles.o \
	src/pathfinding.o \
	src/player.o \
	src/png.o \
	src/potion.o \
	src/profiler.o \
	src/projectiles.o \
	src/region.o \
	src/render_block.o \
	src/render_chunks.o \
	src/render_colors.o \
	src/render_entities.o \
	src/render_gl.o \
	src/render_glint.o \
	src/render_map.o \
	src/render_misc.o \
	src/render_mobs.o \
	src/render_mobs_hostile.o \
	src/render_mobs_passive.o \
	src/render_player.o \
	src/render_post.o \
	src/render_shader.o \
	src/render_terrain_glsl.o \
	src/render_tile.o \
	src/render_util.o \
	src/render_world.o \
	src/sandbox.o \
	src/scoreboard.o \
	src/server_chunks.o \
	src/server_commands.o \
	src/server_headless.o \
	src/server_lan.o \
	src/server_main.o \
	src/server_net.o \
	src/server_play.o \
	src/server_players.o \
	src/server_progress.o \
	src/server_props.o \
	src/server_rcon.o \
	src/server_send.o \
	src/server_track.o \
	src/server_window.o \
	src/skins.o \
	src/sound.o \
	src/soundtype.o \
	src/spawner.o \
	src/stats.o \
	src/structure_block.o \
	src/textures.o \
	src/tile_tick.o \
	src/tileentity.o \
	src/treegen.o \
	src/tutorial.o \
	src/ultrafps.o \
	src/util.o \
	src/village.o \
	src/vorbis.o \
	src/world.o \
	src/zip.o

# Every object depends on every header: the modules include each other freely and this is a from-scratch tree with
# no generated dependency files. Add a new header here when you add one.
HDRS = \
	src/advancements.h \
	src/anvil_convert.h \
	src/assets.h \
	src/audio.h \
	src/block.h \
	src/blocks_internal.h \
	src/commands.h \
	src/cpu.h \
	src/crafting.h \
	src/creative_items.inc \
	src/datafix.h \
	src/dispense.h \
	src/dragon_fight.h \
	src/entity.h \
	src/entity_internal.h \
	src/events.h \
	src/forge.h \
	src/forge/forge_internal.h \
	src/game.h \
	src/gen.h \
	src/gen_biome.h \
	src/gen_structures_io.inc \
	src/drm_input.h \
	src/gl_fb.h \
	src/headless/GL/gl.h \
	src/soft/GL/gl.h \
	src/gui.h \
	src/gui_bidi_tables.h \
	src/gui_container.h \
	src/gui_dateformats.h \
	src/gui_idna_tables.h \
	src/gui_enchant.h \
	src/gui_screens.h \
	src/item.h \
	src/maps.h \
	src/mathx.h \
	src/mod_lua_internal.h \
	src/mods.h \
	src/mods_reg.h \
	src/model.h \
	src/model_entity.h \
	src/model_entity_hostile.h \
	src/model_entity_misc.h \
	src/model_entity_passive.h \
	src/model_entity_tile.h \
	src/net.h \
	src/options.h \
	src/particles.h \
	src/platform.h \
	src/player.h \
	src/profiler.h \
	src/render.h \
	src/render_gl.h \
	src/render_mobs.h \
	src/render_shader.h \
	src/render_tile.h \
	src/render_world.h \
	src/sandbox.h \
	src/sc_thread.h \
	src/scoreboard.h \
	src/server.h \
	src/server_internal.h \
	src/skins.h \
	src/sound.h \
	src/stats.h \
	src/textures.h \
	src/tile_tick.h \
	src/ultrafps.h \
	src/util.h \
	src/village.h \
	src/vorbis.h \
	src/world.h \
	src/world_javamaps.inc

# --- the shell fragments the platform targets share -----------------------------------------------------------
# POSIX make has no conditionals and no functions, but a macro is plain text and a recipe is plain shell, so what
# the platform targets have in common is written once, here, and expanded into each of them.

# One job per CPU, unless the caller already asked for -j: that arrives in MAKEFLAGS, ahead of the " -- " which
# separates make's own flags from command line macros, and the sub-makes inherit it on their own. -j is not in
# POSIX.1-2017 (2024 added it), so it is only passed on when this make accepts it, which a one-line makefile on
# stdin answers; a make without it builds one job at a time rather than failing.
JOBS = jobs=`(nproc || getconf _NPROCESSORS_ONLN || sysctl -n hw.ncpuonline || sysctl -n hw.ncpu) 2>/dev/null || :`; \
	[ -n "$$jobs" ] || jobs=$${NUMBER_OF_PROCESSORS:-4}; \
	jobs="-j$$jobs"; \
	case " $${MAKEFLAGS%% -- *} " in *j*) jobs= ;; esac; \
	[ -z "$$jobs" ] || printf 'j:\n\t@:\n' | $(MAKE) $$jobs -f - j >/dev/null 2>&1 || jobs=

# The required system libraries. Four modules are built on one each, and there is no second implementation of any
# of them in this tree any more:
#
#   zlib        src/compress.c      DEFLATE; vanilla's java.util.zip.Deflater *is* zlib, so the region-file and
#                                   NBT bytes match by construction - tests/test_deflate.c proves it
#   OpenSSL     src/net_crypto.c    the RSA half of the login handshake: bignum, PKCS#1 padding, DER
#   libpng      src/png.c           decoding PNGs out of resource packs and off the network
#   libvorbis   src/vorbis.c        the Ogg Vorbis sound decoder
#
# When tools/deps has been built (Windows, "make deps"), it wins and pkg-config is not consulted at all. That is
# deliberate: an MSYS2 pkg-config on PATH answers with /mingw64 paths, whose libraries are built against MSVCRT
# while the bundled toolchain targets UCRT. Mixing the two runtimes links cleanly and then misbehaves around FILE *,
# errno and file descriptors, and it makes the .exe depend on MSYS2 DLLs (zlib1.dll, libvorbisfile-3.dll, ...) that
# are not on a normal machine's PATH.
# POSIX make cannot test for a library, but this is shell: for each one, ask pkg-config when there is a pkg-config,
# otherwise work through a short list of the spellings its link flags go by, and either way compile and link a
# two-line probe before believing it. What comes out is the include flags in $libflags and the link flags in
# $liblibs, which the platform targets fold into OSFLAGS and PLATFORM_LIBS; anything that will not probe stops the
# build with a message naming it and saying where to get it. The probe is compiled with the same compiler and the
# same platform flags as the client, so a cross build or an OpenBSD /usr/local answers for itself. Set $probe_cc,
# $probe_flags and (where the libraries are not on the default search path, i.e. Windows) $dep_cflags and
# $dep_ldflags before expanding this.
#
#   make                                      find them, or fail saying what is missing
#   make deps                                 Windows: fetch and build them into tools/deps/ first
#   make LIBFLAGS=-I/opt/include LIBLIBS='-L/opt/lib -lz -lssl -lcrypto -lpng -lvorbisfile -lvorbis -logg'
#                                             no probing at all; these are used verbatim
#
# What was linked is printed once per build, and goes into the build/.mode stamp below, so changing the answer
# rebuilds the tree rather than linking objects compiled against two different sets of headers.
#
# FASTLIBS: after the required five, the two optional speed libraries are looked for in build/deps (only there:
# "make fastlibs" puts them there, built the way their probe expects - libspng against zlib-ng) and each one that
# compiles and links adds -DSC_HAVE_<NAME> to the flags and its library to the link. The probe calls a real entry
# point of each (and SPNG_STATIC, as src/png.c defines it), so that an archive that is there but empty, built for
# another target or missing its zlib-ng half fails here rather than at the client's link. Their link flags are also
# written to build/.fastlibs, because a test that links the tree's objects (tests/test_*.c) needs them when the
# objects were built with them: the tests' build lines add `cat build/.fastlibs`, which is empty when there are none.
REQUIRE = libflags=''; liblibs=''; missing=''; \
	try_lib() { \
	  printf '\043include <%s>\nint main(void){%s}\n' "$$1" "$$2" > build/.probe.c; \
	  $$probe_cc $$probe_flags $$3 build/.probe.c -o build/.probe $$4 >/dev/null 2>&1; \
	}; \
	mkdir -p build; \
	if [ -n '$(LIBFLAGS)$(LIBLIBS)' ]; then \
	  libflags='$(LIBFLAGS)'; liblibs='$(LIBLIBS)'; \
	  echo "make: system libraries: as given on the command line" >&2; : > build/.fastlibs; \
	else \
	  pc=''; \
	  for c in pkg-config pkgconf; do \
	    command -v $$c >/dev/null 2>&1 && { pc=$$c; break; }; \
	  done; \
	  case "$$dep_ldflags" in *tools/deps/lib*) [ -d tools/deps/lib ] && pc='' ;; esac; \
	  for name in zlib openssl png vorbis luajit; do \
	    opt=''; \
	    case $$name in \
	      zlib)    mod=zlib;       hdr=zlib.h;              body='return zlibVersion()[0];'; \
	               cands='-lz'; \
	               pkg='zlib1g-dev (apt) / zlib (pkg_add, pkg install); in base on OpenBSD' ;; \
	      openssl) mod=openssl;    hdr=openssl/ssl.h;       body='return SSL_CTX_new(TLS_client_method()) ? 0 : 1;'; \
	               cands='-lssl -lcrypto;-lssl -lcrypto -lbcrypt -lcrypt32 -lws2_32 -ladvapi32 -luser32'; \
	               pkg='libssl-dev (apt) / openssl (pkg install); LibreSSL is in base on OpenBSD' ;; \
	      png)     mod=libpng;     hdr=png.h;               body='return (int)png_access_version_number();'; \
	               cands='-lpng -lz;-lpng16 -lz'; \
	               pkg='libpng-dev (apt) / png (pkg_add, pkg install)' ;; \
	      vorbis)  mod=vorbisfile; hdr=vorbis/vorbisfile.h; body='OggVorbis_File f; return ov_clear(&f);'; \
	               cands='-lvorbisfile -lvorbis -logg -lm'; \
	               pkg='libvorbis-dev (apt) / libvorbis (pkg_add, pkg install)' ;; \
	      luajit)  mod=luajit;     hdr=luajit.h;            body='return luaJIT_setmode((lua_State *)0, 0, 0);'; \
	               cands='-lluajit-5.1;-lluajit-5.1 -lm;-lluajit-5.1 -lm -ldl;-lluajit;-llua51'; \
	               opt=1; \
	               pkg='libluajit-5.1-dev (apt) / luajit (pkg_add, pkg install)' ;; \
	    esac; \
	    cf="$$dep_cflags"; \
	    if [ -n "$$pc" ] && $$pc --exists "$$mod" 2>/dev/null; then \
	      cf="$$cf `$$pc --cflags \"$$mod\" 2>/dev/null`"; \
	      cands=`$$pc --libs "$$mod" 2>/dev/null`; \
	    fi; \
	    ok=''; \
	    saveifs=$$IFS; IFS=';'; \
	    for cand in $$cands; do \
	      IFS=$$saveifs; \
	      if try_lib "$$hdr" "$$body" "$$cf" "$$dep_ldflags $$cand"; then ok="$$cand"; break; fi; \
	      IFS=';'; \
	    done; \
	    IFS=$$saveifs; \
	    if [ -n "$$ok" ] && [ -n "$$opt" ]; then \
	      lc=`sh tools/gen/luacheck.sh "$$probe_cc $$probe_flags $$cf" "$$dep_ldflags $$ok"`; \
	      case "$$lc" in nolua) ok=''; pkg='one that runs here: see above' ;; ?*) ok="$$ok $$lc" ;; esac; \
	    fi; \
	    if [ -n "$$ok" ]; then \
	      case " $$libflags " in *" $$cf "*) ;; *) libflags="$$libflags $$cf" ;; esac; \
	      liblibs="$$liblibs $$ok"; \
	      [ -z "$$opt" ] || libflags="$$libflags -DSC_HAVE_LUA"; \
	    elif [ -n "$$opt" ]; then \
	      echo "make: no LuaJIT ($$pkg) - building without the Lua modding API (docs/manual ch. 19)" >&2; \
	    else \
	      missing="$$missing $$name"; \
	      echo "make: cannot compile and link <$$hdr> - install $$pkg" >&2; \
	    fi; \
	    rm -f build/.probe.c build/.probe build/.probe.exe; \
	  done; \
	  liblibs="$$dep_ldflags$$liblibs"; \
	  fast=''; \
	  [ ! -d build/deps/lib ] || for f in LIBDEFLATE SPNG; do \
	    case $$f in \
	      LIBDEFLATE) h=libdeflate.h; l=-ldeflate; \
	                  b='libdeflate_free_decompressor(libdeflate_alloc_decompressor()); return 0;' ;; \
	      SPNG)       h=spng.h; l='-lspng -lz-ng'; b='spng_ctx_free(spng_ctx_new(0)); return 0;' ;; \
	    esac; \
	    try_lib "$$h" "$$b" '-Ibuild/deps/include -DSPNG_STATIC' "-Lbuild/deps/lib $$l" && fast="$$fast $$l" && \
	      libflags="$$libflags -DSC_HAVE_$$f"; \
	    rm -f build/.probe.c build/.probe build/.probe.exe; \
	  done; \
	  [ -z "$$fast" ] || { libflags="$$libflags -Ibuild/deps/include"; fast="-Lbuild/deps/lib$$fast"; }; \
	  [ -z "$$fast" ] || liblibs="$$fast $$liblibs"; echo "$$fast" > build/.fastlibs; \
	fi; \
	if [ -n "$$missing" ]; then \
	  echo "" >&2; \
	  echo "make: missing required libraries:$$missing" >&2; \
	  echo "  SlopCraft needs zlib, OpenSSL or LibreSSL, libpng and libogg/libvorbis; it carries no copy of any" >&2; \
	  echo "  of them and has no fallback. To get them:" >&2; \
	  echo "    Windows            make deps       (builds them into tools/deps/{include,lib}, then build again)" >&2; \
	  echo "    Debian / Ubuntu    apt install zlib1g-dev libssl-dev libpng-dev libvorbis-dev" >&2; \
	  echo "    OpenBSD            pkg_add png libvorbis        (zlib and LibreSSL are in base)" >&2; \
	  echo "    FreeBSD / NetBSD   pkg install png libvorbis openssl" >&2; \
	  echo "  Or say where they are yourself, e.g." >&2; \
	  echo "    make LIBFLAGS=-I/opt/include LIBLIBS='-L/opt/lib -lz -lssl -lcrypto -lpng -lvorbisfile -lvorbis -logg'" >&2; \
	  echo "" >&2; \
	  exit 1; \
	fi; \
	echo "make: system libraries:$$liblibs" >&2

# The Forge compatibility layer, probed for the way LuaJIT above is probed for and for the same reason: it is
# optional, it is worth having when it can be had, and a build that silently leaves it out is exactly how a .jar
# in the mods folder comes to do nothing with nobody able to say why.
#
# It is NOT free, which is why this is a probe and not an unconditional yes: it needs a JDK at build time, twice
# over - <jni.h> for src/forge/*.c, and javac for the shim jar the layer loads mods against. Everything else
# about it is free, and was measured rather than assumed: the JVM is opened at run time and never linked
# against, so the binary still starts on a machine with no Java; forge_boot returns on its first line when there
# is no .jar in mods/, so it costs one branch per run; -DFORGE reaches only three calls in game.c and one log
# line in mods.c, so a game with no mods is the game it was; and the layer is 2.5 kB of the executable.
#
# So: a JDK here means the client the player runs loads .jar mods, and no JDK means it does not and says so -
# on the main menu's Mods screen as well as in the log (src/mods.c, src/gui_menus.c), because a log warning is
# not where anyone looks for their mods. "make forge" stays the explicit form: it fails when there is no JDK
# rather than quietly building without the layer, and it rebuilds the Java half rather than reusing the jar
# that is already there.
#
# The probe itself is tools/gen/forge.sh, which explains why it is a file; what comes back is $forge_obj and
# $forge_flags. Expand this after REQUIRE and pass both on to "exe", with $forge_ld added to LDEXTRA: on OpenBSD,
# the link flags of a client with the JVM inside it (tools/gen/jvmlink.sh, as "make forge" links it), and the
# client removed so that it is linked again with them - the link rule depends on the objects only. Empty elsewhere,
# when the layer is not in, and when the caller named the layer's objects itself ("make forge" links its own).
FORGE_PROBE = forge_obj='$(FORGE_OBJ)'; forge_flags='$(FORGE_FLAGS)'; forge_ld=; \
	if [ -z "$$forge_obj$$forge_flags" ]; then \
	  eval "`sh tools/gen/forge.sh '$(MAKE)'`"; \
	  [ -z "$$forge_obj" ] || forge_ld=`sh tools/gen/jvmlink.sh '$(CC)' '$(EXE)'`; \
	  [ -z "$$forge_ld" ] || rm -f '$(EXE)'; \
	fi

# Objects are built beside their sources, so there is exactly one src/world.o for the whole tree - but the headless
# front end compiles it differently (-Isrc/headless -DSC_HEADLESS), and linking a mixture of the two would either
# fail to find the GL entry points or silently pull in the real ones. Each front end therefore stamps build/.mode
# with the way it compiles, and clears the objects when the stamp it finds is not its own; switching between
# "make" and "make headless" costs a full rebuild and nothing worse. Set "mode" before expanding this. The plain
# "exe" target, where the caller passes every macro by hand, is not stamped: the objects are then the caller's.
# The Forge flags are part of the stamp (once: those FORGE_PROBE settled on where a front end ran it, the
# FORGE_FLAGS macro elsewhere) for the same reason: "make forge" compiles src/game.c with -DFORGE and a plain
# build does not, and an object built one way must never survive into the other. So is CFLAGS: an AddressSanitizer
# build (make CFLAGS='... -fsanitize=address') leaves instrumented objects behind that a plain build would
# otherwise link as they are, since nothing about them looks out of date.
#
# The objects are cleared with three shell globs rather than named one by one, and that is not just brevity. A
# recipe is handed to the shell as one string, and the make bundled with the Windows toolchain truncates that
# string at 8 kB - at which point the shell either reports "unexpected EOF" on a recipe that is perfectly well
# formed or, worse, runs the part it was given. This macro is expanded inside every front end's recipe alongside
# $(REQUIRE), and it used to name $(OBJS): once the tree had grown to 150 objects that alone put "make headless"
# over the limit, cut off the OSFLAGS and EXE of its sub-make, and compiled the client without -Isrc/headless or
# the library include path ("zlib.h: file not found"). Every object of the tree is src/*.o, src/forge/*.o or
# src/tls/*.o - without the third, the TLS client would survive a mode change compiled the other way - so these
# three globs are all of them, whatever is added later. Unix make has no such limit; keeping this line short is
# what keeps the Windows build working.
MODE = mkdir -p build; \
	mode="$$mode$${forge_flags-$(FORGE_FLAGS)} $(CFLAGS)"; \
	[ "`cat build/.mode 2>/dev/null`" = "$$mode" ] || rm -f src/*.o src/forge/*.o src/tls/*.o; \
	echo "$$mode" > build/.mode

# Where a BSD keeps what is not in base, for the front ends that do not go through a platform target (headless,
# server, tty): /usr/local on FreeBSD and OpenBSD, pkgsrc's /usr/pkg on NetBSD - whose run-time linker does not
# search it, hence the -Wl,-R - and nothing on Linux. Sets loc_cf and loc_lb.
LOCALDIRS = case `uname -s` in \
	  FreeBSD|OpenBSD) loc_cf=-I/usr/local/include; loc_lb=-L/usr/local/lib ;; \
	  NetBSD) loc_cf=-I/usr/pkg/include; loc_lb='-L/usr/pkg/lib -Wl,-R/usr/pkg/lib' ;; \
	  *) loc_cf=; loc_lb= ;; \
	esac

# The tail of every Unix target. The target sets audio_obj, audio_lib, os_flags and os_libs before expanding it;
# AUDIO=alsa or AUDIO=sndio in the environment overrides the audio backend without naming the object file.
UNIX_BUILD = probe_cc='$(CC)'; probe_flags="$$os_flags $$os_libs"; dep_cflags=''; dep_ldflags=''; $(REQUIRE); \
	$(FORGE_PROBE); \
	mode="windowed$$libflags"; $(MODE); \
	case "$$AUDIO" in \
	  alsa)  audio_obj=src/audio_alsa.o;  audio_lib=-lasound ;; \
	  sndio) audio_obj=src/audio_sndio.o; audio_lib=-lsndio ;; \
	esac; \
	pobj='$(PLATFORM_OBJ)'; [ -n "$$pobj" ] || pobj=src/platform_x11.o; \
	aobj='$(AUDIO_OBJ)'; [ -n "$$aobj" ] || aobj="$$audio_obj"; \
	libs='$(PLATFORM_LIBS)'; [ -n "$$libs" ] || libs="-lX11 -lGL -lm -lpthread $$audio_lib $$os_libs"; \
	osf='$(OSFLAGS)'; [ -n "$$osf" ] || osf="$$os_flags"; \
	$(MAKE) $$jobs CC='$(CC)' CFLAGS='$(CFLAGS)' PLATFORM_OBJ="$$pobj" AUDIO_OBJ="$$aobj" \
	  PLATFORM_LIBS="$$libs $$liblibs" OSFLAGS="$$osf $$libflags" EXE='$(EXE)' \
	  FORGE_OBJ="$$forge_obj" FORGE_FLAGS="$$forge_flags" LDEXTRA='$(LDEXTRA) '"$$forge_ld" exe

# --- the default target: detect, then re-run make on one of the platform targets ------------------------------

all:
	@case $$(uname -s) in \
	  MINGW*|MSYS*|CYGWIN*|Windows_NT) target=windows ;; \
	  Linux)   target=linux ;; \
	  FreeBSD) target=freebsd ;; \
	  OpenBSD) target=openbsd ;; \
	  NetBSD)  target=netbsd ;; \
	  *) target=linux; \
	     echo "make: $$(uname -s) is not a system this Makefile knows; trying the Xlib + GLX + ALSA front" >&2; \
	     echo "      end. See the Makefile's header comment to pass the macros yourself." >&2 ;; \
	esac; \
	$(MAKE) $$target

# --- the platform targets: fill in the macros the caller left alone, then build -------------------------------

# The bundled toolchain goes on PATH here rather than in the caller's shell, so that plain make is enough. The
# directory is resolved with cd + pwd, not with $PWD: make sets PWD to a Windows path (C:/...), and a drive letter
# in a colon-separated PATH is two broken entries.
windows:
	@$(JOBS); \
	toolchain=`cd $(WIN_TOOLCHAIN) 2>/dev/null && pwd -P || :`; \
	[ -z "$$toolchain" ] || { PATH="$$toolchain:$$PATH"; export PATH; }; \
	compiler='$(CC)'; \
	command -v "$$compiler" >/dev/null 2>&1 || compiler=clang; \
	command -v "$$compiler" >/dev/null 2>&1 || compiler=gcc; \
	probe_cc="$$compiler"; probe_flags=''; \
	dep_cflags='-Itools/deps/include'; dep_ldflags='-Ltools/deps/lib'; $(REQUIRE); \
	$(FORGE_PROBE); \
	mode="windowed$$libflags"; $(MODE); \
	out='$(EXE)'; case "$$out" in *.exe) ;; *) out="$$out.exe" ;; esac; \
	pobj='$(PLATFORM_OBJ)'; [ -n "$$pobj" ] || pobj=src/platform_win32.o; \
	aobj='$(AUDIO_OBJ)'; [ -n "$$aobj" ] || aobj=src/audio_win32.o; \
	libs='$(PLATFORM_LIBS)'; [ -n "$$libs" ] || libs='-lopengl32 -lgdi32 -luser32 -lwinmm -lws2_32'; \
	res='$(RES_OBJ)'; \
	if [ -z "$$res" ]; then \
	  if ! command -v '$(WINDRES)' >/dev/null 2>&1; then \
	    echo "make: no $(WINDRES) on PATH, building without an icon" >&2; \
	  elif [ -f build/slopcraft.ico ] || sh tools/gen/mkicon.sh . build/slopcraft.ico; then \
	    res=build/slopcraft_res.o; \
	  else \
	    echo "make: building without an icon (vanilla's icons are not in assets/)" >&2; \
	  fi; \
	fi; \
	$(MAKE) $$jobs CC="$$compiler" CFLAGS='$(CFLAGS)' PLATFORM_OBJ="$$pobj" AUDIO_OBJ="$$aobj" \
	  PLATFORM_LIBS="$$libs $$liblibs" OSFLAGS='$(OSFLAGS)'" $$libflags" EXE="$$out" RES_OBJ="$$res" \
	  WINDRES='$(WINDRES)' FORGE_OBJ="$$forge_obj" FORGE_FLAGS="$$forge_flags" exe

# Linux and FreeBSD: ALSA, and _POSIX_C_SOURCE because glibc hides parts of what the client uses without it.
linux:
	@$(JOBS); \
	audio_obj=src/audio_alsa.o; audio_lib=-lasound; \
	os_flags='-D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE'; os_libs=; \
	$(UNIX_BUILD)

# FreeBSD: X11 and every package (ALSA's port, libpng, libvorbis, LuaJIT) live under /usr/local, which its run-time
# linker already searches (ldconfig's hints), so only the compile and link need telling.
freebsd:
	@$(JOBS); \
	audio_obj=src/audio_alsa.o; audio_lib=-lasound; \
	os_flags='-D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE -I/usr/local/include'; os_libs='-L/usr/local/lib'; \
	$(UNIX_BUILD)

# OpenBSD is the primary Unix target: X11 lives in /usr/X11R6, ports headers in /usr/local, audio goes through
# sndio, and its libc exposes what we need by default - _POSIX_C_SOURCE would hide parts of it.
openbsd:
	@$(JOBS); \
	audio_obj=src/audio_sndio.o; audio_lib=-lsndio; \
	os_flags='-I/usr/X11R6/include -I/usr/local/include'; os_libs='-L/usr/X11R6/lib -L/usr/local/lib'; \
	$(UNIX_BUILD)

# NetBSD: X11 is in /usr/X11R7 and pkgsrc in /usr/pkg, and neither is on the run-time linker's default path, so
# each -L comes with the -Wl,-R that records it in the binary (as pkgsrc's own builds do).
netbsd:
	@$(JOBS); \
	audio_obj=src/audio_sndio.o; audio_lib=-lsndio; \
	os_flags='-D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE -I/usr/X11R7/include -I/usr/pkg/include'; \
	os_libs='-L/usr/X11R7/lib -Wl,-R/usr/X11R7/lib -L/usr/pkg/lib -Wl,-R/usr/pkg/lib'; \
	$(UNIX_BUILD)

# --- the headless front end -----------------------------------------------------------------------------------

# build/slopcraft-headless: the same client with no window system and no GL under it. src/platform_headless.o
# implements platform.h with an off-screen framebuffer and injected input, src/gl_null.o implements the OpenGL 1.1
# the client calls (state is real, nothing is rasterised), and -Isrc/headless makes <GL/gl.h> mean
# src/headless/GL/gl.h so no GL header from the system is read. The link line carries no user32, gdi32, opengl32,
# X11 or GL: check it with "llvm-readobj --coff-imports build/slopcraft-headless.exe" on Windows or
# "ldd build/slopcraft-headless" on Unix. It needs no display server, no DISPLAY and no GPU; its use is the tests
# and scripted runs (--script, --frames, --screenshot), which drive it exactly as they drive the windowed build.
# The audio backend is the system's, as it always is, but the headless client never opens the device
# (sound_init_offline): sounds are still resolved, scheduled and mixed, they just go nowhere.
headless:
	@$(JOBS); $(LOCALDIRS); \
	hflags='-Isrc/headless -DSC_HEADLESS'; \
	out='$(EXE)'; [ "$$out" != build/slopcraft ] || out=build/slopcraft-headless; \
	case `uname -s` in \
	  MINGW*|MSYS*|CYGWIN*|Windows_NT) \
	    toolchain=`cd $(WIN_TOOLCHAIN) 2>/dev/null && pwd -P || :`; \
	    [ -z "$$toolchain" ] || { PATH="$$toolchain:$$PATH"; export PATH; }; \
	    compiler='$(CC)'; \
	    command -v "$$compiler" >/dev/null 2>&1 || compiler=clang; \
	    command -v "$$compiler" >/dev/null 2>&1 || compiler=gcc; \
	    case "$$out" in *.exe) ;; *) out="$$out.exe" ;; esac; \
	    audio_obj=src/audio_win32.o; audio_lib='-lwinmm -lws2_32'; os_flags= ;; \
	  OpenBSD|NetBSD) \
	    compiler='$(CC)'; audio_obj=src/audio_sndio.o; audio_lib="-lsndio -lm -lpthread $$loc_lb"; \
	    os_flags="$$loc_cf" ;; \
	  *) \
	    compiler='$(CC)'; audio_obj=src/audio_alsa.o; audio_lib="-lasound -lm -lpthread $$loc_lb"; \
	    os_flags="-D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE $$loc_cf" ;; \
	esac; \
	case "$$AUDIO" in \
	  alsa)  audio_obj=src/audio_alsa.o;  audio_lib="-lasound -lm -lpthread $$loc_lb" ;; \
	  sndio) audio_obj=src/audio_sndio.o; audio_lib="-lsndio -lm -lpthread $$loc_lb" ;; \
	esac; \
	probe_cc="$$compiler"; probe_flags="$$os_flags"; \
	dep_cflags=''; dep_ldflags=''; \
	case `uname -s` in \
	  MINGW*|MSYS*|CYGWIN*|Windows_NT) dep_cflags='-Itools/deps/include'; dep_ldflags='-Ltools/deps/lib' ;; \
	esac; \
	$(REQUIRE); \
	mode="headless$$libflags"; $(MODE); \
	pobj='$(PLATFORM_OBJ)'; [ -n "$$pobj" ] || pobj='src/platform_headless.o src/gl_null.o'; \
	aobj='$(AUDIO_OBJ)'; [ -n "$$aobj" ] || aobj="$$audio_obj"; \
	libs='$(PLATFORM_LIBS)'; [ -n "$$libs" ] || libs="$$audio_lib"; \
	osf='$(OSFLAGS)'; [ -n "$$osf" ] || osf="$$os_flags"; \
	$(MAKE) $$jobs CC="$$compiler" CFLAGS='$(CFLAGS)' PLATFORM_OBJ="$$pobj" AUDIO_OBJ="$$aobj" \
	  PLATFORM_LIBS="$$libs $$liblibs" OSFLAGS="$$osf $$hflags $$libflags" EXE="$$out" exe

# --- the dedicated server -------------------------------------------------------------------------------------

# build/slopcraft-server: the standalone server (server.h). It links the world, block, item, entity, generator,
# command and protocol code the client links - that code is what a server does - and none of the three things a
# server has no business having: src/platform_headless.o stands in for the window system, src/gl_null.o for the
# OpenGL 1.1 (both shared with "make headless", whose whole point is that they import nothing), and
# src/server_headless.o for audio.h, so no waveOut, no ALSA and no sndio is linked either. The link line is
# -lws2_32 on Windows and -lm -lpthread on Unix, plus the four required libraries; there is no -lopengl32,
# -lgdi32, -luser32, -lwinmm, -lX11, -lGL, -lasound or -lsndio anywhere on it.
#
#   make server         build build/slopcraft-server(.exe)
#   make server-check   build it and print its imports, failing if a window, GL or audio library is among them
#
# -DSC_SERVER takes main() out of game.c and puts src/server_main.c's in instead; -DSC_HEADLESS -Isrc/headless is
# the headless front end's compile, so <GL/gl.h> means src/headless/GL/gl.h and no system GL header is read. That
# is a compile of its own, so build/.mode stamps it "server" and switching between "make" and "make server"
# costs a full rebuild, exactly as switching to "make headless" or "make tty" does.
server:
	@$(JOBS); $(LOCALDIRS); \
	hflags='-Isrc/headless -DSC_HEADLESS -DSC_SERVER'; \
	out='$(EXE)'; [ "$$out" != build/slopcraft ] || out=build/slopcraft-server; \
	case `uname -s` in \
	  MINGW*|MSYS*|CYGWIN*|Windows_NT) \
	    toolchain=`cd $(WIN_TOOLCHAIN) 2>/dev/null && pwd -P || :`; \
	    [ -z "$$toolchain" ] || { PATH="$$toolchain:$$PATH"; export PATH; }; \
	    compiler='$(CC)'; \
	    command -v "$$compiler" >/dev/null 2>&1 || compiler=clang; \
	    command -v "$$compiler" >/dev/null 2>&1 || compiler=gcc; \
	    case "$$out" in *.exe) ;; *) out="$$out.exe" ;; esac; \
	    sys_libs='-lws2_32'; os_flags= ;; \
	  OpenBSD|NetBSD) \
	    compiler='$(CC)'; sys_libs="-lm -lpthread $$loc_lb"; os_flags="$$loc_cf" ;; \
	  *) \
	    compiler='$(CC)'; sys_libs="-lm -lpthread $$loc_lb"; \
	    os_flags="-D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE $$loc_cf" ;; \
	esac; \
	probe_cc="$$compiler"; probe_flags="$$os_flags"; \
	dep_cflags=''; dep_ldflags=''; \
	case `uname -s` in \
	  MINGW*|MSYS*|CYGWIN*|Windows_NT) dep_cflags='-Itools/deps/include'; dep_ldflags='-Ltools/deps/lib' ;; \
	esac; \
	$(REQUIRE); \
	mode="server$$libflags"; $(MODE); \
	pobj='$(PLATFORM_OBJ)'; [ -n "$$pobj" ] || pobj='src/platform_headless.o src/gl_null.o'; \
	libs='$(PLATFORM_LIBS)'; [ -n "$$libs" ] || libs="$$sys_libs"; \
	osf='$(OSFLAGS)'; [ -n "$$osf" ] || osf="$$os_flags"; \
	$(MAKE) $$jobs CC="$$compiler" CFLAGS='$(CFLAGS)' PLATFORM_OBJ="$$pobj" AUDIO_OBJ= \
	  PLATFORM_LIBS="$$libs $$liblibs" OSFLAGS="$$osf $$hflags $$libflags" EXE="$$out" exe

# The honesty check: whatever the linker actually recorded, not what the recipe above intended. llvm-readobj on
# Windows, ldd (or objdump -p) on Unix; if neither is there the check says so and does not pretend to pass.
server-check: server
	@out='$(EXE)'; [ "$$out" != build/slopcraft ] || out=build/slopcraft-server; \
	[ -f "$$out.exe" ] && out="$$out.exe"; \
	bad='opengl32|gdi32|user32|winmm|dsound|xaudio|libX11|libGL|libasound|libsndio|libpulse|libjack'; \
	rd=''; \
	command -v llvm-readobj >/dev/null 2>&1 && rd=llvm-readobj; \
	[ -x $(WIN_TOOLCHAIN)/llvm-readobj.exe ] && rd=$(WIN_TOOLCHAIN)/llvm-readobj.exe; \
	if [ -n "$$rd" ]; then \
	  "$$rd" --coff-imports "$$out" | sed -n 's/^ *Name: //p' | sort -u > build/.imports || exit 1; \
	elif command -v ldd >/dev/null 2>&1; then \
	  ldd "$$out" > build/.imports || exit 1; \
	elif command -v objdump >/dev/null 2>&1; then \
	  objdump -p "$$out" | sed -n 's/^ *NEEDED *//p' > build/.imports || exit 1; \
	else \
	  echo "make: no llvm-readobj, ldd or objdump on PATH; cannot check $$out's imports" >&2; exit 1; \
	fi; \
	[ -s build/.imports ] || { echo "make: could not read $$out's imports" >&2; rm -f build/.imports; exit 1; }; \
	echo "$$out links:"; sed 's/^/  /' build/.imports; \
	if grep -Eiq "$$bad" build/.imports; then \
	  rm -f build/.imports; \
	  echo "make: $$out links a window, GL or audio library - see the server target" >&2; exit 1; \
	fi; \
	rm -f build/.imports; \
	echo "make: $$out links no window, GL or audio library"

# --- the terminal front end -----------------------------------------------------------------------------------

# build/slopcraft-tty: the same client again, with no window system, but with a picture. src/platform_tty.o
# implements platform.h against a terminal: the framebuffer goes to stdout as 24-bit ANSI colour (two pixels a
# cell, U+2580), the keyboard and the mouse come from stdin, and the terminal is restored on the way out
# including on a signal. -DSC_TTY turns on the --tty-mode, --tty-size and --tty-render options in game.c.
#
# Under X, the keyboard's real state comes from libX11, which src/platform_tty.c dlopens at run time rather than
# linking (a terminal build must run where there is no X at all). dlopen is in libc on the BSDs and on glibc 2.34
# and later; older glibc keeps it in libdl, so a Linux link adds -ldl, which on a newer glibc is an empty stub.
#
# Where that framebuffer comes from is decided HERE, not at run time, because src/gl_soft.c and libGL define the
# same symbols and a binary links one or the other. EGL is preferred, and the probe below is the REQUIRE
# fragment's try_lib, the same compile-and-link test the required libraries get:
#
#   EGL        src/gl_egl.o: a real OpenGL with no window system at all - Mesa's surfaceless platform or a
#              pbuffer, a desktop GL context (eglBindAPI(EGL_OPENGL_API); the client is fixed-function and GLES
#              has none), and glReadPixels once a frame. On a machine with no GPU Mesa's llvmpipe rasterises it,
#              in software but in a conformant GL, threaded and vectorised. Taken wherever EGL and <GL/gl.h>
#              compile and link, which on Linux and the BSDs means wherever Mesa is installed.
#   software   src/gl_soft.o: this tree's own rasteriser, no GL library involved. -Isrc/soft makes <GL/gl.h>
#              mean src/soft/GL/gl.h (generated by tools/gen/gen_softgl.py), so no GL header or library from the
#              system is read or linked either. The fallback, and what a Windows build gets unless Mesa has been
#              fetched: it links the console half of kernel32, which every build links anyway, and no opengl32,
#              gdi32, user32, X11 or GL - check with "llvm-readobj --coff-imports".
#
# Windows and EGL. The bundled toolchain has no EGL and this tree carries no Mesa, so by default the probe below
# finds nothing and the rasteriser is what gets built. But "sh tools/deps/fetch.sh mesa" downloads a prebuilt
# Mesa (a third-party BINARY, not built from source here - read tools/deps/manifest.txt before running it), and
# then the probe finds EGL and Windows takes the same path as Linux: surfaceless EGL, desktop GL, llvmpipe.
# It is worth knowing why that works, because it looks as though it should not. Mesa's libEGL.dll and its
# opengl32.dll are two thin front doors onto one libgallium_wgl.dll, so the GL entry points the client links
# against - which on Windows always come from an opengl32.dll - are dispatched to whatever context is current,
# including one EGL made. With the SYSTEM opengl32.dll instead, they are Microsoft's GDI OpenGL, which knows
# nothing about that context and answers NULL to glGetString. Mesa's DLLs therefore have to be found first, and
# Windows will only do that for a DLL sitting beside the .exe - PATH is searched after system32, so putting
# them on PATH does nothing at all. That is why this target puts the EGL-linked binary in build/mesa together
# with the DLLs, and leaves build/slopcraft.exe alone: dropping Mesa's opengl32.dll into build/ would silently
# take the ordinary windowed build off the GPU driver too.
#
# Which one was built is printed by the build and is in the start-up log. To decide yourself:
#
#   make tty                  probe, and prefer EGL
#   TTY_GL=soft make tty      the rasteriser even on a machine with Mesa
#   TTY_GL=egl make tty       EGL, and fail rather than fall back
#
# Objects are shared with the other front ends, so build/.mode gives each of these two its own stamp and
# switching costs a rebuild.
tty:
	@$(JOBS); $(LOCALDIRS); \
	out='$(EXE)'; [ "$$out" != build/slopcraft ] || out=build/slopcraft-tty; \
	case `uname -s` in \
	  MINGW*|MSYS*|CYGWIN*|Windows_NT) \
	    toolchain=`cd $(WIN_TOOLCHAIN) 2>/dev/null && pwd -P || :`; \
	    [ -z "$$toolchain" ] || { PATH="$$toolchain:$$PATH"; export PATH; }; \
	    compiler='$(CC)'; \
	    command -v "$$compiler" >/dev/null 2>&1 || compiler=clang; \
	    command -v "$$compiler" >/dev/null 2>&1 || compiler=gcc; \
	    case "$$out" in *.exe) ;; *) out="$$out.exe" ;; esac; \
	    [ ! -f tools/deps/mesa/lib/libEGL.dll.a ] || mesa=tools/deps/mesa; \
	    audio_obj=src/audio_win32.o; audio_lib='-lwinmm -lws2_32'; os_flags= ;; \
	  OpenBSD|NetBSD) \
	    compiler='$(CC)'; audio_obj=src/audio_sndio.o; audio_lib="-lsndio -lm -lpthread $$loc_lb"; \
	    os_flags="$$loc_cf" ;; \
	  *) \
	    compiler='$(CC)'; audio_obj=src/audio_alsa.o; audio_lib="-lasound -lm -lpthread $$loc_lb"; \
	    os_flags="-D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE $$loc_cf" ;; \
	esac; \
	case "$$AUDIO" in \
	  alsa)  audio_obj=src/audio_alsa.o;  audio_lib="-lasound -lm -lpthread $$loc_lb" ;; \
	  sndio) audio_obj=src/audio_sndio.o; audio_lib="-lsndio -lm -lpthread $$loc_lb" ;; \
	esac; \
	dl_lib=; [ "`uname -s`" != Linux ] || dl_lib=-ldl; \
	mkdir -p build; \
	tryg() { \
	  printf '\043include <%s>\nint main(void){%s}\n' "$$1" "$$2" > build/.probe.c; \
	  "$$compiler" $$os_flags $$egl_cf build/.probe.c -o build/.probe $$egl_lb >/dev/null 2>&1; \
	}; \
	tgl="$$TTY_GL"; egl_cf=''; egl_lb='-lEGL -lGL'; pc=''; \
	case "$$tgl" in soft|egl|"") ;; *) echo "make: TTY_GL=$$tgl is not one of soft, egl" >&2; exit 1 ;; esac; \
	for c in pkg-config pkgconf; do \
	  command -v $$c >/dev/null 2>&1 && { pc=$$c; break; }; \
	done; \
	if [ -n "$$pc" ] && $$pc --exists egl gl 2>/dev/null; then \
	  egl_cf=`$$pc --cflags egl gl 2>/dev/null`; egl_lb=`$$pc --libs egl gl 2>/dev/null`; \
	fi; \
	[ -z "$$mesa" ] || { egl_cf="-I$$mesa/include"; egl_lb="-L$$mesa/lib -lEGL -lopengl32"; }; \
	if [ "$$tgl" != soft ] && tryg EGL/egl.h 'return eglInitialize(0,0,0)==0;' && \
	   tryg GL/gl.h 'glFinish(); return 0;'; then \
	  tgl=egl; \
	elif [ "$$tgl" = egl ]; then \
	  echo "make: TTY_GL=egl: no EGL (apt install libegl-dev libgl-dev; Windows: sh tools/deps/fetch.sh mesa)" >&2; \
	  exit 1; \
	fi; \
	rm -f build/.probe.c build/.probe build/.probe.exe; \
	if [ "$$tgl" = egl ]; then \
	  hflags="-DSC_TTY $$egl_cf"; gobj=src/gl_egl.o; gl_libs="$$egl_lb"; mode=tty-egl; \
	  [ -z "$$mesa" ] || { out=build/mesa/`basename "$$out"`; sh tools/deps/fetch.sh mesa-dlls build/mesa; }; \
	  echo "make: terminal front end: EGL, desktop GL (Mesa llvmpipe with no GPU):$$egl_lb" >&2; \
	  [ -z "$$mesa" ] || echo "make: $$out - beside the Mesa DLLs it loads" >&2; \
	else \
	  hflags='-Isrc/soft -DSC_SOFTGL -DSC_TTY'; gobj=src/gl_soft.o; gl_libs=''; mode=tty; \
	  echo "make: terminal front end: src/gl_soft.c, this tree's own software rasteriser (no EGL here)" >&2; \
	fi; \
	pobj='$(PLATFORM_OBJ)'; [ -n "$$pobj" ] || pobj="src/platform_tty.o $$gobj"; \
	aobj='$(AUDIO_OBJ)'; [ -n "$$aobj" ] || aobj="$$audio_obj"; \
	libs='$(PLATFORM_LIBS)'; [ -n "$$libs" ] || libs="$$gl_libs $$audio_lib $$dl_lib"; \
	osf='$(OSFLAGS)'; [ -n "$$osf" ] || osf="$$os_flags"; \
	$(MAKE) $$jobs CC="$$compiler" CFLAGS='$(CFLAGS)' PLATFORM_OBJ="$$pobj" AUDIO_OBJ="$$aobj" \
	  PLATFORM_LIBS="$$libs" OSFLAGS="$$osf" EXE="$$out" TTY_MODE="$$mode" TTY_HFLAGS="$$hflags" tty-link

# The second half of "make tty", and not something to run by hand: the first half worked out the front end and
# passed it here in macros, exactly as every front end passes its answer to "exe". It is split in two for one
# unglamorous reason - a recipe is handed to the shell as a single string and the make bundled with the Windows
# toolchain truncates that string at 8 kB. What happens then is worse than an error: the shell runs the part it
# was given, which here got as far as printing the front end it had chosen, and then simply stops, with nothing
# built and a zero exit status. $(REQUIRE) alone is 4.4 kB of that budget, and the terminal front end is the one
# target that also has a GL to probe for, which together went over. Each half is now around half the limit.
tty-link:
	@$(JOBS); \
	probe_cc='$(CC)'; probe_flags='$(OSFLAGS)'; dep_cflags=''; dep_ldflags=''; \
	case `uname -s` in \
	  MINGW*|MSYS*|CYGWIN*|Windows_NT) dep_cflags='-Itools/deps/include'; dep_ldflags='-Ltools/deps/lib' ;; \
	esac; \
	$(REQUIRE); \
	$(FORGE_PROBE); \
	mode='$(TTY_MODE)'"$$libflags"; $(MODE); \
	$(MAKE) $$jobs CC='$(CC)' CFLAGS='$(CFLAGS)' PLATFORM_OBJ='$(PLATFORM_OBJ)' AUDIO_OBJ='$(AUDIO_OBJ)' \
	  PLATFORM_LIBS='$(PLATFORM_LIBS) '"$$liblibs" OSFLAGS='$(OSFLAGS) $(TTY_HFLAGS) '"$$libflags" EXE='$(EXE)' \
	  FORGE_OBJ="$$forge_obj" FORGE_FLAGS="$$forge_flags" LDEXTRA='$(LDEXTRA) '"$$forge_ld" exe

# --- the DRM/KMS front end ------------------------------------------------------------------------------------

# build/slopcraft-drm: the game on a bare console, driving the display through DRM/KMS with no X server, no
# Wayland compositor and no terminal. src/platform_drm.o implements platform.h on top of libdrm; the keyboard and
# the mouse come from src/drm_input_evdev.o on Linux (/dev/input/event*) and src/drm_input_wscons.o on OpenBSD
# (/dev/wskbd, /dev/wsmouse) - both objects are always on the link line and the one that is not this system's
# compiles to nothing. Linux and OpenBSD only: the mode setting would port to FreeBSD and NetBSD unchanged, the
# input would not, and a front end that half works on a machine with no other way to see anything is worse than
# one that says so. See src/platform_drm.c's header comment for the whole design.
#
# There are two rendering paths and the choice is made HERE, not at run time, because src/gl_soft.c and libGL
# define the same symbols and a binary links one or the other:
#
#   hardware   libdrm + GBM + EGL asking for a desktop GL context, so the fixed-function renderer runs unchanged
#              on the GPU. Chosen when GBM and EGL are both found, which means Mesa is installed.
#   software   DRM dumb buffers scanned out directly with src/gl_soft.o rasterising - the same software GL the
#              terminal front end uses. No Mesa, libdrm and nothing else, works wherever DRM does, much slower,
#              so it renders 854x480 by default and scales that up to the mode (--drm-render changes it).
#
# The probe is the REQUIRE fragment's try_lib, the same compile-and-link test the required libraries get, so a
# GBM that is installed but not usable falls back rather than failing the build. To decide yourself:
#
#   make drm                  probe, and prefer the hardware path
#   DRM_GL=soft make drm      the software path even on a machine with Mesa
#   DRM_GL=gbm make drm       the hardware path, and fail rather than fall back
#
# Which one was built is in the start-up log and in the build line below. Objects are shared with the other front
# ends, so build/.mode gives each of these two its own stamp and switching costs a rebuild.
drm:
	@$(JOBS); \
	case `uname -s` in \
	  Linux|OpenBSD) ;; \
	  *) echo "make drm: the DRM front end supports Linux (evdev) and OpenBSD (wscons) only; this is `uname -s`." >&2; \
	     echo "  The mode setting is portable, the input is not - see src/drm_input.h." >&2; \
	     exit 1 ;; \
	esac; \
	out='$(EXE)'; [ "$$out" != build/slopcraft ] || out=build/slopcraft-drm; \
	compiler='$(CC)'; \
	case `uname -s` in \
	  OpenBSD) \
	    audio_obj=src/audio_sndio.o; audio_lib='-lsndio -lm -lpthread'; \
	    os_flags='-I/usr/local/include -I/usr/X11R6/include -I/usr/X11R6/include/libdrm'; \
	    os_libs='-L/usr/local/lib -L/usr/X11R6/lib' ;; \
	  *) \
	    audio_obj=src/audio_alsa.o; audio_lib='-lasound -lm -lpthread'; \
	    os_flags='-D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE -I/usr/include/libdrm'; os_libs= ;; \
	esac; \
	case "$$AUDIO" in \
	  alsa)  audio_obj=src/audio_alsa.o;  audio_lib='-lasound -lm -lpthread' ;; \
	  sndio) audio_obj=src/audio_sndio.o; audio_lib='-lsndio -lm -lpthread' ;; \
	esac; \
	probe_cc="$$compiler"; probe_flags="$$os_flags $$os_libs"; dep_cflags=''; dep_ldflags=''; \
	$(REQUIRE); \
	pc=''; \
	for c in pkg-config pkgconf; do \
	  command -v $$c >/dev/null 2>&1 && { pc=$$c; break; }; \
	done; \
	drm_cflags=''; drm_libs='-ldrm'; \
	if [ -n "$$pc" ] && $$pc --exists libdrm 2>/dev/null; then \
	  drm_cflags=`$$pc --cflags libdrm 2>/dev/null`; drm_libs=`$$pc --libs libdrm 2>/dev/null`; \
	fi; \
	if try_lib xf86drmMode.h 'drmModeFreeResources(drmModeGetResources(0)); return drmAvailable();' \
	     "$$drm_cflags" "$$drm_libs"; then \
	  echo "make: libdrm:$$drm_libs" >&2; \
	else \
	  echo "make: cannot compile and link <xf86drmMode.h> - the DRM front end needs libdrm and has no" >&2; \
	  echo "  fallback. To get it:" >&2; \
	  echo "    Debian / Ubuntu    apt install libdrm-dev" >&2; \
	  echo "    OpenBSD            it is in xenocara, in base" >&2; \
	  echo "  Or say where it is: make drm LIBFLAGS=... PLATFORM_LIBS='-ldrm ...'" >&2; \
	  rm -f build/.probe.c build/.probe; \
	  exit 1; \
	fi; \
	gl_mode="$$DRM_GL"; gbm_cflags=''; gbm_libs='-lgbm -lEGL -lGL'; \
	if [ -n "$$pc" ] && $$pc --exists gbm egl 2>/dev/null; then \
	  gbm_cflags=`$$pc --cflags gbm egl 2>/dev/null`; gbm_libs="`$$pc --libs gbm egl 2>/dev/null` -lGL"; \
	fi; \
	case "$$gl_mode" in \
	  soft) echo "make: DRM_GL=soft: the software path, gl_soft.c on dumb buffers" >&2 ;; \
	  gbm|hardware|"") \
	    if try_lib gbm.h 'return gbm_create_device(0) == 0;' "$$gbm_cflags" "$$gbm_libs" && \
	       try_lib EGL/egl.h 'return eglInitialize(0, 0, 0) == 0;' "$$gbm_cflags" "$$gbm_libs"; then \
	      gl_mode=gbm; echo "make: GBM + EGL:$$gbm_libs" >&2; \
	    elif [ "$$DRM_GL" = gbm ] || [ "$$DRM_GL" = hardware ]; then \
	      echo "make: DRM_GL=$$DRM_GL was asked for but GBM and EGL could not be compiled and linked." >&2; \
	      echo "  Install them (apt install libgbm-dev libegl-dev libgl-dev; OpenBSD: they are in base)," >&2; \
	      echo "  or build the software path with DRM_GL=soft make drm." >&2; \
	      rm -f build/.probe.c build/.probe; \
	      exit 1; \
	    else \
	      gl_mode=soft; \
	      echo "make: no usable GBM + EGL; building the software path (gl_soft.c on DRM dumb buffers)." >&2; \
	      echo "      Install libgbm-dev, libegl-dev and libgl-dev for the hardware one." >&2; \
	    fi ;; \
	  *) echo "make: DRM_GL=$$gl_mode is not one of soft, gbm" >&2; exit 1 ;; \
	esac; \
	rm -f build/.probe.c build/.probe; \
	if [ "$$gl_mode" = gbm ]; then \
	  hflags="-DSC_DRM $$drm_cflags $$gbm_cflags"; \
	  dpobj='src/platform_drm.o src/drm_input_evdev.o src/drm_input_wscons.o'; \
	  gl_libs="$$drm_libs $$gbm_libs"; mode=drm-gbm; \
	else \
	  hflags="-Isrc/soft -DSC_SOFTGL -DSC_DRM -DSC_DRM_SOFT $$drm_cflags"; \
	  dpobj='src/platform_drm.o src/drm_input_evdev.o src/drm_input_wscons.o src/gl_soft.o'; \
	  gl_libs="$$drm_libs"; mode=drm-soft; \
	fi; \
	mode="$$mode$$libflags"; $(MODE); \
	pobj='$(PLATFORM_OBJ)'; [ -n "$$pobj" ] || pobj="$$dpobj"; \
	aobj='$(AUDIO_OBJ)'; [ -n "$$aobj" ] || aobj="$$audio_obj"; \
	libs='$(PLATFORM_LIBS)'; [ -n "$$libs" ] || libs="$$gl_libs $$audio_lib $$os_libs"; \
	osf='$(OSFLAGS)'; [ -n "$$osf" ] || osf="$$os_flags"; \
	$(MAKE) $$jobs CC="$$compiler" CFLAGS='$(CFLAGS)' PLATFORM_OBJ="$$pobj" AUDIO_OBJ="$$aobj" \
	  PLATFORM_LIBS="$$libs $$liblibs" OSFLAGS="$$osf $$hflags $$libflags" EXE="$$out" exe

# --- the plain target, and the rules --------------------------------------------------------------------------

exe: $(EXE)

# build/.libs records the link flags, so that tests/run.sh ("make check") links the tests that use the tree's
# objects against exactly the libraries those objects were built for - the platform's, the audio backend's, LuaJIT
# when it was found and the speed libraries when they were - on every system, rather than guessing them again.
$(EXE): $(OBJS) $(TLS_OBJ) $(PLATFORM_OBJ) $(AUDIO_OBJ) $(RES_OBJ) $(FORGE_OBJ)
	mkdir -p build
	$(CC) $(CFLAGS) $(OSFLAGS) $(FORGE_FLAGS) -o $(EXE) $(OBJS) $(TLS_OBJ) $(PLATFORM_OBJ) $(AUDIO_OBJ) $(RES_OBJ) $(FORGE_OBJ) $(PLATFORM_LIBS) $(LDEXTRA)
	echo '$(PLATFORM_LIBS) $(LDEXTRA)' > build/.libs

build/slopcraft_res.o: src/slopcraft.rc build/slopcraft.ico
	$(WINDRES) -I build -O coff -o build/slopcraft_res.o src/slopcraft.rc

build/slopcraft.ico: tools/gen/mkicon.sh
	sh tools/gen/mkicon.sh . build/slopcraft.ico

# One line, not four: PLATFORM_OBJ, AUDIO_OBJ and FORGE_OBJ are empty until a target fills them in, and an empty
# target list is a syntax error.
$(OBJS) $(TLS_OBJ) $(PLATFORM_OBJ) $(AUDIO_OBJ) $(FORGE_OBJ): $(HDRS)
# forge_bridge.c includes the simulated entities' half of the bridge (slopcraft.forge.Sim)
src/forge/forge_bridge.o: src/forge/forge_sim.inc
# forge_ext.c includes FML's plumbing: ChunkDataEvent, missing mappings, the handshake and the rest (fgmisc)
src/forge/forge_ext.o: src/forge/forge_fml.inc
# ... and the LWJGL GL natives generated by java/tools/GenGlNatives.java (forge_gl_natives.inc)
src/forge/forge_ext.o: src/forge/forge_gl_natives.inc
# mod_lua_sys.c includes the Lua half of the systems API, made of the .lua files by tools/gen/lua2inc.sh
src/mod_lua_sys.o: src/mod_lua_sys_lua.inc
src/mod_lua_sys_lua.inc: src/mod_lua_sys.lua src/mod_lua_fluid.lua src/mod_lua_gui.lua src/mod_lua_struct.lua tools/gen/lua2inc.sh
	sh tools/gen/lua2inc.sh src/mod_lua_sys.lua src/mod_lua_fluid.lua src/mod_lua_gui.lua src/mod_lua_struct.lua > src/mod_lua_sys_lua.inc

.SUFFIXES:
.SUFFIXES: .c .o

.c.o:
	$(CC) $(CFLAGS) $(OSFLAGS) $(FORGE_FLAGS) -c $< -o $@

# --- the optional Forge compatibility layer -------------------------------------------------------------------
# Builds the client with the embedded JVM in it and then the Java side beside it. Everything else about the build
# is unchanged, and the result still runs on a machine with no Java: the JVM library is looked for and opened at
# run time, nothing links against it, and the layer says one line and stands aside when there is none. The JDK is
# needed here only for jni.h. tools/gen/findjdk.sh chooses it, as it does for java/Makefile: JAVA_HOME, a bundled
# tools/jdk*, then the system's own (/usr/local/jdk-* on OpenBSD) - only ever a JDK whose javac runs on this machine,
# because a Windows JDK copied along with the tree has a jni_md.h that clang rejects elsewhere (__declspec). Every
# directory under its include/ goes on the include path, which is how the per-system jni_md.h (include/win32,
# include/linux, include/openbsd) is found without naming the system. See docs/manual/ch/19-forge.tex.
# full and full-mods are two makes, one after the other: full-mods compiles the test mods against build/java/
# real-mcp and genout, which full deletes and writes again, and in one make with -j (which this Makefile passes
# down) they ran side by side - a first build failed with "build the full shim first", a rebuild with a class
# file of real-mcp vanishing under the reader (java.nio.file.NoSuchFileException).
# On OpenBSD the client is linked for the JVM it runs in-process: -z wxneeded for HotSpot's code cache, -z nobtcfi
# for its generated code, and it must then sit on a file system mounted wxallowed (tools/gen/jvmlink.sh says why).
# The client is removed first so that it IS linked again: the link rule depends on the objects only, so a client
# linked earlier without the flags (by make, or by a make forge before them) was otherwise kept as it was.
forge:
	@set -e; jh=`JAVA_HOME='$(JAVA_HOME)' sh tools/gen/findjdk.sh`; \
	[ -n "$$jh" ] || { echo "make forge: no JDK for jni.h (set JAVA_HOME)" >&2; exit 1; }; \
	[ -f "$$jh/include/jni.h" ] || { echo "make forge: no $$jh/include/jni.h" >&2; exit 1; }; \
	inc="-I$$jh/include"; \
	for d in "$$jh/include"/*/; do [ -d "$$d" ] && inc="$$inc -I$$d"; done; \
	jl=`sh tools/gen/jvmlink.sh '$(CC)' '$(EXE)'`; \
	[ -z "$$jl" ] || echo "make forge: linking with $$jl for the JVM inside the client (tools/gen/jvmlink.sh)"; \
	[ -z "$$jl" ] || rm -f '$(EXE)'; \
	$(MAKE) FORGE_OBJ='src/forge/forge_main.o src/forge/forge_jvm.o src/forge/forge_bridge.o src/forge/forge_ext.o' FORGE_FLAGS="-DFORGE $$inc" \
	  LDEXTRA="$(LDEXTRA) $$jl"
	@if [ -f libraries/com/mojang/minecraft/1.12.2/minecraft-1.12.2-client.jar ] && [ -f tools/mcp/joined.srg ] && \
	   [ -f tools/forge/forge-1.12.2-14.23.5.2860-universal.jar ] && [ -f tools/forge/forge-1.12.2-14.23.5.2860-sources.jar ]; then \
	  echo "forge: the vanilla jar, the mappings and Forge's jars are here: building the full shim (java/Makefile, full)"; \
	  $(MAKE) -f java/Makefile ROOT=. full && $(MAKE) -f java/Makefile ROOT=. full-mods; \
	else \
	  echo "forge: building the loader-only shim (the full one needs libraries/, tools/mcp and tools/forge: see java/Makefile)"; \
	  $(MAKE) -f java/Makefile ROOT=.; \
	fi

# --- release and profile-guided builds ---------------------------------------------------------------------------
#
# RELEASE_CFLAGS is CFLAGS with -O3 and link-time optimisation (-flto=auto: clang and gcc both take it; the link
# line passes CFLAGS too, so the link is the LTO link). Measured on the benchmarks of the manual's ch. 16 against
# the plain -O2 build: terrain generation 13 % and chunk meshing 16 % fewer cycles; with the profile of "make pgo"
# 16 % and 25 %. Same results bit for bit: test_gen's vanilla oracle and the mesh checksum agree.
#
# Floating point is the thing to be careful with, and the reason these flags are spelled out instead of left to
# taste. Java rounds every multiply and every add on its own; a C compiler may fuse a*b+c into one FMA instruction
# wherever the target has one (-march=native on most x86 since 2013, -mfma), and one rounding instead of two moves
# worldgen and the simulation off vanilla's numbers. -ffp-contract=off forbids that here, and src/util.h repeats it
# as a pragma for clang so that a hand-written -march=native cannot reintroduce it either. -ffast-math and -Ofast must
# never be used: they reorder sums and drop the IEEE rules wholesale. No -march either: the binary has to run on
# any x86_64, and the SIMD paths choose themselves at run time (src/cpu.c).
#
# "make pgo": an instrumented client (the same flags plus the compiler's profiling instrumentation) plays
# tests/scripts/pgo.txt off-screen in a throwaway game directory under build/pgo - a new world, a sprinting
# flight over fresh terrain, chunk reloads, night, mobs, the inventory - and writes a profile when it quits; the
# release build is then compiled again with that profile. clang writes build/pgo/game/*.profraw (the game runs in
# its game directory), which llvm-profdata merges; gcc writes a .gcda beside every object, which -fprofile-use
# finds there. Either way the training only steers code layout and inlining: the program computes exactly what it
# did.
RELEASE_CFLAGS = -O3 -g -std=c99 -Wall -Wextra -Wno-unused-parameter -Wmissing-prototypes -Isrc -ffp-contract=off -flto=auto

release:
	@$(MAKE) CFLAGS='$(RELEASE_CFLAGS)' EXE='$(EXE)'

pgo:
	@set -e; toolchain=`cd $(WIN_TOOLCHAIN) 2>/dev/null && pwd -P || :`; \
	[ -z "$$toolchain" ] || { PATH="$$toolchain:$$PATH"; export PATH; }; \
	cc='$(CC)'; command -v "$$cc" >/dev/null 2>&1 || cc=clang; \
	if "$$cc" --version 2>/dev/null | grep clang >/dev/null; then \
	  command -v llvm-profdata >/dev/null 2>&1 || { echo "make pgo: clang needs llvm-profdata on PATH" >&2; exit 1; }; \
	  gen=-fprofile-instr-generate=train-%p.profraw; \
	  use="-fprofile-instr-use=build/pgo/merged.profdata -Wno-profile-instr-out-of-date -Wno-profile-instr-unprofiled"; \
	else \
	  gen='-fprofile-generate -fprofile-update=prefer-atomic'; use='-fprofile-use -fprofile-partial-training -Wno-missing-profile'; \
	  rm -f src/*.gcda src/tls/*.gcda src/forge/*.gcda; \
	fi; \
	rm -rf build/pgo; mkdir -p build/pgo/game; \
	printf 'enableVsync:false\nmaxFps:260\nrenderDistance:8\n' > build/pgo/game/options.txt; \
	$(MAKE) CFLAGS='$(RELEASE_CFLAGS) '"$$gen" EXE=build/pgo/slopcraft-train; \
	exe=build/pgo/slopcraft-train; [ ! -f $$exe.exe ] || exe=$$exe.exe; \
	echo "make pgo: training run (tests/scripts/pgo.txt, off-screen, a few minutes)"; \
	$$exe --gamedir build/pgo/game --new-world train 1234567 --script tests/scripts/pgo.txt --width 854 --height 480 \
	  --no-show > build/pgo/train.log 2>&1 || { echo "make pgo: the training run failed: build/pgo/train.log" >&2; exit 1; }; \
	if "$$cc" --version 2>/dev/null | grep clang >/dev/null; then llvm-profdata merge -o build/pgo/merged.profdata build/pgo/game/*.profraw; rm -f train-*.profraw; fi; \
	$(MAKE) CFLAGS='$(RELEASE_CFLAGS) '"$$use" EXE='$(EXE)'

# The test worlds the headless tests open, under build/testgame/saves. Not part of all, and not something the
# tests do for themselves as a whole: three of the four are generated here from a pinned seed and generator (a
# few hundred bytes of level.dat each, reproducible anywhere), but the fourth is a subset copied out of one of
# the user's own saves, because test_core, test_mobs and test_deflate check our NBT, entity and DEFLATE output
# against bytes a real vanilla 1.12.2 client wrote. tools/testworlds.sh is the whole recipe and can be run
# directly; tests/testworlds.h declares the worlds and is what the tests themselves read, so the two cannot
# drift. Needs the objects, so "make" first.
testworlds:
	@sh tools/testworlds.sh

# The test suites: tests/run.sh, which builds each suite against the objects the last build left in src/ and runs
# it (logs in build/tmp/test_<suite>.log, a summary at the end, non-zero exit when one failed). Like install it
# builds nothing of the client itself, so that a release or PGO build is what gets tested: run "make" (or
# "make release") first, and "make testworlds" once, for the worlds several suites open. SUITES picks some:
#
#   make check                          every suite
#   make check SUITES='server saves'    just those; "sh tests/run.sh --list" names them
#
# See docs/manual/ch/17-testing.tex for what each suite covers.
SUITES =

check: FORCE
	sh tests/run.sh $(SUITES)

# The manual. Not part of all: it needs a TeX installation, which building the client does not. The rules are the
# manual's own, in docs/manual/Makefile: it prefers latexmk and falls back to running pdflatex twice, and LaTeX's
# files go to docs/manual/build/. A per-user TeX Live on Windows is often not on PATH, so add it when it is there.
# FORCE because there is a directory called docs: POSIX.1-2017 has no .PHONY, and to a make that follows it, a
# target that exists and has no prerequisites is up to date, so "make docs" would do nothing at all.
docs: FORCE
	@for tex in "$$HOME"/AppData/Local/Programs/texlive/*/bin/windows; do \
	  [ -d "$$tex" ] && PATH="$$PATH:$$tex"; \
	done; \
	export PATH; \
	cd docs/manual && $(MAKE)

# --- the dependencies, for Windows only -----------------------------------------------------------------------
# zlib, libpng, libogg + libvorbis and LibreSSL's libcrypto have to be there before the client will build. Every
# Unix ships all four as packages, so on Linux, FreeBSD, OpenBSD and NetBSD this target is the wrong answer -
# install them with pkg_add, pkg or apt (the manual's ch. 2 lists the package names) and go straight to "make".
# Windows ships none of them and has no package manager to ask, which is what this is for: tools/deps/fetch.sh downloads
# the five tarballs named in tools/deps/manifest.txt, checks each against the SHA-256 recorded there and against
# the project's GPG signature where there is one, and builds them from source with the same bundled clang the
# client is built with, into tools/deps/include and tools/deps/lib. Static libraries, so the .exe needs no DLLs
# beside it. Re-running skips whatever is already built; "make deps-clean" throws it all away.
#
#   make deps          fetch, verify and build all five; ten minutes or so from nothing, of which six are
#                      compiling (five of those LibreSSL) and the rest is fetching 50MB of tarballs. Running it
#                      again when everything is built takes ten seconds and builds nothing.
#   make deps-clean    remove tools/deps/{src,build,include,lib,gnupg,mesa}, about 200MB
#
# There is a sixth thing fetch.sh can fetch and it is not part of "make deps", deliberately: Mesa for Windows,
# which is a prebuilt binary rather than source compiled here. It is opt-in, by name, and nothing needs it:
#
#   sh tools/deps/fetch.sh mesa
#
# What it enables is "make tty" drawing through a real OpenGL (llvmpipe) instead of src/gl_soft.c, and the
# ordinary windowed build being runnable with no GPU driver at all. What it costs is trusting a third party's
# 80MB of DLLs; tools/deps/manifest.txt spells out exactly what the pinned SHA-256s do and do not prove, and
# not running that one command is the whole of opting out.

deps:
	sh tools/deps/fetch.sh

deps-clean:
	sh tools/deps/fetch.sh clean

# --- the optional speed libraries -----------------------------------------------------------------------------
# libdeflate, libspng and zlib-ng (libspng's inflate), built with their own CMake and ninja, static, with $(CC),
# into build/deps - which the REQUIRE fragment then finds on the next build (see FASTLIBS there). This does not
# download anything: the sources come from tools/deps/src/dl_*, where "sh tools/deps/fetch.sh fastlibs" puts them
# (pinned by SHA-256 in tools/deps/manifest.txt). Needs cmake and ninja on PATH; a few minutes, most of it zlib-ng's
# configure. Not part of all: a tree without them is the same game, only slower to load.
#
#   sh tools/deps/fetch.sh fastlibs   once: download, verify and unpack the three source archives
#   make fastlibs                     build all three
#   make fastlibs-clean               remove build/deps; the next build goes back to zlib and libpng alone

fastlibs:
	CC='$(CC)' sh tools/deps/fastlibs.sh

fastlibs-clean:
	sh tools/deps/fastlibs.sh clean

# --- the example mods -----------------------------------------------------------------------------------------
# A mod only exists as far as the player is concerned when it is in their game directory, so this puts the
# examples there. The Lua ones are copied as directories, exactly as a player would; the Forge one is the jar
# built by "make forge" (or "cd java && make"), and this target says so rather than failing when it is absent,
# because building it needs a JDK and the Lua half does not.
#
#   make example-mods                       into 1.12.2/mods, the default game directory
#   make example-mods GAMEDIR=build/testgame   into another one
#
# Nothing else in the game directory is touched, and re-running it overwrites only those entries.

GAMEDIR = 1.12.2

example-mods:
	@set -e; d='$(GAMEDIR)/mods'; \
	mkdir -p "$$d"; \
	for m in docs/examples/mods/*/; do \
	  name=`basename "$$m"`; \
	  rm -rf "$$d/$$name"; \
	  cp -r "$$m" "$$d/$$name"; \
	  echo "mods: installed $$d/$$name (Lua)"; \
	done; \
	if [ -f build/testmods/hellomod.jar ]; then \
	  cp build/testmods/hellomod.jar "$$d/hellomod.jar"; \
	  echo "mods: installed $$d/hellomod.jar (Forge)"; \
	else \
	  echo "mods: no build/testmods/hellomod.jar yet - run \"make forge\" for the Forge example"; \
	fi; \
	if [ -f build/testmods/coppercraft.jar ]; then \
	  echo "mods: not installing build/testmods/coppercraft.jar: it is the Forge twin of the Lua coppercraft and"; \
	  echo "mods:   has the same mod id - put it in a game directory of its own (docs/examples/mods/README.md)"; \
	fi; \
	echo "mods: start the game and open Mods on the main menu"

# --- installing -----------------------------------------------------------------------------------------------
# For the Unix systems: "make && make install", or "make release && make install". install installs the client
# that is already built and builds nothing itself: it used to depend on all, and all re-runs the platform target
# with the default CFLAGS, whose build/.mode stamp differs from a release or PGO build's - so "make release && make
# install" cleared the optimised objects, rebuilt at -O2 and installed that. With nothing built it stops and says so.
# DESTDIR stages the install somewhere else, for packaging, and PREFIX decides where it ends up; both are plain
# macros, and an undefined DESTDIR expands to nothing, so nothing here needs a conditional.
#
#   make install                        /usr/local/bin/slopcraft and .../share/man/man6/slopcraft.6
#   make install PREFIX=$HOME/.local    a per-user install
#   make install DESTDIR=/tmp/pkg       staged, for a package
#   make uninstall                      removes exactly those two files, same macros
#
# mkdir -p, cp and chmod rather than install(1), which is not a POSIX utility. The binary is installed under the
# name "slopcraft" whatever EXE was built as. Only the executable and the manual page are installed: the game
# data (resources/, assets/ and the game directory) is the player's own and stays where it is, which is what
# --root and --gamedir are for - an installed binary's own search for resources/ would land on PREFIX.

PREFIX = /usr/local
BINDIR = $(PREFIX)/bin
MANDIR = $(PREFIX)/share/man/man6

install: FORCE
	@[ -f '$(EXE)' ] || { echo "make install: no $(EXE) - build it first (make, make release or make pgo)" >&2; exit 1; }
	mkdir -p $(DESTDIR)$(BINDIR)
	mkdir -p $(DESTDIR)$(MANDIR)
	cp $(EXE) $(DESTDIR)$(BINDIR)/slopcraft
	chmod 755 $(DESTDIR)$(BINDIR)/slopcraft
	cp docs/slopcraft.6 $(DESTDIR)$(MANDIR)/slopcraft.6
	chmod 644 $(DESTDIR)$(MANDIR)/slopcraft.6

uninstall:
	rm -f $(DESTDIR)$(BINDIR)/slopcraft
	rm -f $(DESTDIR)$(MANDIR)/slopcraft.6

# build/testgame is deliberately NOT removed: it holds the worlds the tests open, one of which is a copy out of the
# user's own saves that only "make testworlds" can put back (tests/testworlds.h). (This used to be two "@#" lines
# in the recipe, but a strict POSIX make takes a # in a command line as the start of a comment.)
clean:
	rm -f $(OBJS)
	rm -f src/forge/forge_main.o src/forge/forge_jvm.o src/forge/forge_bridge.o src/forge/forge_ext.o
	rm -f $(TLS_OBJ)
	rm -f src/platform_x11.o src/platform_win32.o src/platform_headless.o src/gl_null.o
	rm -f src/platform_tty.o src/gl_soft.o src/gl_egl.o
	rm -f src/platform_drm.o src/drm_input_evdev.o src/drm_input_wscons.o
	rm -f src/audio_sndio.o src/audio_alsa.o src/audio_win32.o
	rm -f build/slopcraft build/slopcraft.exe build/slopcraft_res.o build/slopcraft.ico
	rm -f build/slopcraft-headless build/slopcraft-headless.exe
	rm -f build/slopcraft-forge.jar
	rm -rf build/java build/testmods
	rm -f build/slopcraft-tty build/slopcraft-tty.exe
	rm -f build/slopcraft-drm build/.mode build/.libs
	rm -f build/slopcraft-server build/slopcraft-server.exe
	rm -f build/.probe.c build/.probe build/.probe.exe
	rm -f build/.imports
	rm -f build/testworlds build/testworlds.exe
	rm -f src/*.gcda src/tls/*.gcda src/forge/*.gcda
	rm -rf build/pgo

# Always out of date, and so is whatever names it as a prerequisite (see docs). The empty command is needed: GNU
# make counts a target with no rule at all as updated, but POSIX does not say so and pdpmake does not do it.
FORCE:
	@:

# .PHONY is POSIX.1-2024; to a POSIX.1-2017 make it is an ordinary target that nothing asks for, so it costs nothing.
.PHONY: all exe windows linux freebsd openbsd netbsd headless tty tty-link drm server server-check forge release pgo example-mods install uninstall clean docs testworlds deps deps-clean
.PHONY: fastlibs fastlibs-clean check
