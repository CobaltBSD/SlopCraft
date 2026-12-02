#!/bin/sh
# tests/run.sh - build and run the test suites (what "make check" runs).
#
#	sh tests/run.sh                 every suite
#	sh tests/run.sh server saves    just those
#	sh tests/run.sh --list          the suite names
#
# Run from the root of the tree after "make" (the suites that drive the whole engine link the objects the build left
# in src/ and src/forge/, with game.c compiled once more with its main() renamed). Each suite prints its own lines;
# the summary at the end is one line per suite with its exit code, and the script exits non-zero when any failed.
# Logs go to build/tmp/test_<suite>.log (build/asan/tmp/ with ASAN=1).
#
# Windows: the bundled llvm-mingw under tools/ and the libraries under tools/deps are used when present. Unix: cc and
# the system libraries, with each system's include and library directories, audio backend and threads library in
# place of the Windows ones. The suites that link the tree's objects link them against build/.libs when it is there:
# the link flags the Makefile used for the client those objects went into (the platform, the audio backend, LuaJIT
# and the speed libraries as the REQUIRE probe found them), so they need no guessing on any system.
#
# A suite whose prerequisite is missing says so and counts as skipped, not failed: mods and luareg without LuaJIT
# (the build's -DSC_HAVE_LUA, in build/.mode), forge without a JDK's jni.h, png without build/deps ("make fastlibs"),
# forgefix, screentest and fluidmix without the full shim and its test mods (a client built with the Forge layer in,
# FORGE=yes, where the full shim's inputs are: see java/Makefile), screentest and fluidmix also without LuaJIT,
# forgetty also without a terminal build with the layer in (make FORGE=yes tty).
# None of the suites is Windows-only; what differs per system is only how they are linked.
#
#	ASAN=1 sh tests/run.sh [suite ...]     the same under AddressSanitizer (make check ASAN=1); see ASAN below

cd "$(dirname "$0")/.." || exit 1
# pwd -P, not $PWD: under make (make check) PWD is a Windows path, C:/..., and a drive letter in a colon-separated
# PATH is two broken entries - the bundled toolchain would then not be found
ROOT=$(pwd -P)

case "$(uname -s 2>/dev/null)" in
MINGW*|MSYS*|CYGWIN*|Windows_NT) WIN=1 ;;
*) WIN=0 ;;
esac

if [ "$WIN" = 1 ]; then
	TC=$(ls -d tools/llvm-mingw-*/bin 2>/dev/null | head -1)
	[ -n "$TC" ] && PATH="$ROOT/$TC:$PATH" && export PATH
	CC=${CC:-clang}
	EXE=.exe
	DEPS_I="-Itools/deps/include"
	DEPS_L="-Ltools/deps/lib"
	SYS_GL="-lopengl32 -lgdi32 -luser32 -lwinmm -lws2_32"
	SYS_NET="-lws2_32"
	SYS_CRYPTO="-lssl -lcrypto -lbcrypt -lcrypt32"
	SYS_EXTRA="-ldbghelp"
	LUA="-lluajit-5.1"
	AUDIO_SRC=src/audio_win32.c
	AUDIO_LIB="-lwinmm"
else
	CC=${CC:-cc}
	EXE=
	# as the Makefile's platform targets, and from the same place, tools/gen/frontend.sh: the target this system's
	# "make" builds (linux for one it does not know), where X11 and the packages live, the audio backend, and
	# _POSIX_C_SOURCE everywhere but OpenBSD, whose libc it would hide parts of. The system's audio backend, whatever
	# AUDIO= says: the suites compile their own copy of it.
	eval "$(sh tools/gen/frontend.sh all 2>/dev/null)"
	eval "$(AUDIO= sh tools/gen/frontend.sh "$target" "$CC")"
	DEPS_I=$os_flags; DEPS_L=$os_libs
	AUDIO_SRC=${audio_obj%.o}.c; AUDIO_LIB=$audio_lib
	SYS_DL=; [ "$target" != linux ] || SYS_DL=-ldl   # dlopen: libdl before glibc 2.34
	SYS_GL="-lGL -lX11 $AUDIO_LIB -lpthread $SYS_DL"
	SYS_NET="-lpthread"
	SYS_CRYPTO="-lssl -lcrypto"
	SYS_EXTRA=
	LUA=$(pkg-config --libs luajit 2>/dev/null || echo -lluajit-5.1)
	[ -n "$(pkg-config --cflags luajit 2>/dev/null)" ] && DEPS_I="$DEPS_I $(pkg-config --cflags luajit)"
fi
FAST=$(cat build/.fastlibs 2>/dev/null)
CFLAGS="-std=c99 -O2 -Wall -Wextra -Wno-unused-parameter -ffp-contract=off -Isrc $DEPS_I"
# the Lua runtime only when the build found it: its objects then call into it, and otherwise nothing does
HAVE_LUA=0
grep -e -DSC_HAVE_LUA build/.mode >/dev/null 2>&1 && HAVE_LUA=1
[ "$HAVE_LUA" = 1 ] || LUA=
if [ -s build/.libs ]; then
	ALL_LIBS="$(cat build/.libs) $SYS_EXTRA -lm"
else
	ALL_LIBS="$SYS_GL $FAST $DEPS_L -lpng -lz -lvorbisfile -lvorbis -logg $SYS_CRYPTO $LUA -lm $SYS_EXTRA"
fi

# ASAN=1 (make check ASAN=1): every suite under AddressSanitizer. The objects the suites link are compiled once more
# from their sources, with the flags the last build recorded in build/.cflags and the sanitizer's, into build/asan/ -
# never over the build's own src/*.o, so a plain build and its tests are untouched and the next ASAN=1 run recompiles
# only what changed (a source newer than its object; everything when a header or the flags changed). The suites'
# executables and logs go to build/asan/tmp, and the suites that run the client (forgefix, screentest, fluidmix) run
# build/asan/slopcraft, linked from the same objects. tools/gen/frontend.sh says how this system does it: the flags,
# and on Windows clang's runtime DLL (libclang_rt.asan_dynamic-x86_64.dll), which is copied next to every one of those
# executables because Windows looks beside the executable first; on Unix clang and gcc link the runtime in. Leak
# checking is off unless ASAN_OPTIONS says otherwise: a suite exits with its worlds still allocated. Run "make" first,
# as for the plain suites; a report ends its suite with a non-zero exit and is counted in the summary.
ASAN=${ASAN:-}
[ "$ASAN" != 0 ] || ASAN=
TB=tmp                         # the suites' executables and logs, under build/
OBJROOT=                       # where the objects the suites link are: src/ itself, or build/asan/src
CLIENT=./build/slopcraft$EXE   # the client forgefix, screentest and fluidmix run
if [ -n "$ASAN" ]; then
	fe=$(sh tools/gen/frontend.sh asan "$CC" "${TC:-.}" build/slopcraft) || exit 1
	eval "$fe"
	CC=$compiler
	CFLAGS="$CFLAGS $asan_flags"
	TB=asan/tmp
	OBJROOT=build/asan/
	CLIENT=./build/asan/slopcraft$EXE
	mkdir -p build/asan/tmp
	if [ -n "$asan_dll" ]; then cp -p "$asan_dll" build/asan/tmp/ && cp -p "$asan_dll" build/asan/ || exit 1; fi
	ASAN_OPTIONS=${ASAN_OPTIONS:-detect_leaks=0}
	export ASAN_OPTIONS
fi
T=build/$TB
mkdir -p build/tmp $T

# ASAN=1: each object the last build left (src/*.o, src/forge/*.o, src/tls/*.o, game.o too, for the client) compiled
# again from its source into build/asan/, a CPU's worth at a time, when it is missing or older than its source - all
# of them when a header or the flags are newer than the last run's (build/asan/.cflags)
asan_objects() {
	[ -f build/.cflags ] || { echo "ASAN=1: no build/.cflags - run \"make\" first"; return 1; }
	aflags="$(cat build/.cflags) $asan_flags"
	stamp=build/asan/.cflags
	every=
	[ -f $stamp ] && [ "$(cat $stamp)" = "$aflags" ] || every=1
	hdrs=$(ls src/*.h src/*.inc src/forge/*.h src/forge/*.inc src/headless/GL/gl.h src/soft/GL/gl.h 2>/dev/null)
	[ -n "$every" ] || [ -z "$(find $hdrs -newer $stamp 2>/dev/null | head -n 1)" ] || every=1
	jobs=$( (nproc || getconf _NPROCESSORS_ONLN || sysctl -n hw.ncpuonline) 2>/dev/null) || jobs=
	[ -n "$jobs" ] || jobs=${NUMBER_OF_PROCESSORS:-4}
	rm -f build/asan/.failed
	running=0; built=0
	for o in $(ls src/[a-z]*.o src/forge/*.o src/tls/*.o 2>/dev/null); do
		c=${o%.o}.c; a=build/asan/$o
		[ -f "$c" ] || continue
		[ -n "$every" ] || [ ! -f "$a" ] || [ -n "$(find "$c" -newer "$a")" ] || continue
		mkdir -p "$(dirname "$a")"
		( $CC $aflags -c "$c" -o "$a" || { rm -f "$a"; echo "$c" >> build/asan/.failed; } ) &
		running=$((running + 1)); built=$((built + 1))
		[ $running -lt $jobs ] || { wait; running=0; }
	done
	wait
	if [ -f build/asan/.failed ]; then echo "ASAN=1: could not compile $(cat build/asan/.failed | tr '\n' ' ')"; return 1; fi
	echo "$aflags" > $stamp
	echo "ASAN=1: $built object(s) compiled into build/asan"
}

# ASAN=1: build/asan/slopcraft from those objects, once a run, for the suites that run the client
ASAN_CLIENT=
asan_client() {
	[ -n "$ASAN" ] && [ -z "$ASAN_CLIENT" ] || return 0
	ASAN_CLIENT=1
	[ -f build/asan/src/game.o ] || return 0
	$CC $CFLAGS -o build/asan/slopcraft$EXE $(ls build/asan/src/[a-z]*.o build/asan/src/forge/*.o build/asan/src/tls/*.o \
		build/slopcraft_res.o 2>/dev/null) $ALL_LIBS || rm -f build/asan/slopcraft$EXE
}

# The suites that link the whole engine: name, the directory they run in (build: "cd build && ./x .."; root:
# "./build/x"), and extra compile flags.
FULL="advancements:build blocks:build commands:build dispense:build dragon:build gui:build integration:build
items:build maps:build mobs:build physics:build tiles:build saves:root server:root skins:build mods:root:-DSC_HAVE_LUA
luareg:build luasys:build luafluid:build luastruct:build luaview:build vehicles:build portal:build"
SOLO="core net gen forge forgefix screentest fluidmix forgetty particles render_chunks sound_mix ultrafps png deflate tty_input gl_soft simd"
ALL="$(for s in $FULL; do echo "$s" | cut -d: -f1; done | tr '\n' ' ')$SOLO"

if [ "$1" = "--list" ]; then echo "$ALL"; exit 0; fi
[ $# -eq 0 ] && set -- $ALL

objs() { ls src/[a-z]*.o src/forge/*.o src/tls/*.o 2>/dev/null | grep -v '^src/game\.o$' | sed "s|^|$OBJROOT|"; }

GAME_NOMAIN=
game_nomain() {
	[ -n "$GAME_NOMAIN" ] && return 0
	GAME_NOMAIN=$T/game_nomain_run.o
	$CC $CFLAGS -Dmain=slopcraft_game_main -c src/game.c -o $GAME_NOMAIN
}

# build_<suite> writes $T/test_<suite>$EXE (build/tmp, or build/asan/tmp with ASAN=1); run_<suite> runs it
build_full() { # suite extra-cflags
	if [ ! -f src/world.o ]; then echo "$1: no objects in src/ - run \"make\" first"; return 1; fi
	case $1 in
	mods|luareg|luaview|vehicles) [ "$HAVE_LUA" = 1 ] || { echo "$1: skipped (the build has no LuaJIT: no -DSC_HAVE_LUA in build/.mode)"; return 2; } ;;
	esac
	game_nomain || return 1
	$CC $CFLAGS $2 tests/test_$1.c $(objs) $GAME_NOMAIN -o $T/test_$1$EXE $ALL_LIBS
}

# The sources most solo suites link, named once so that moving a helper between them is one line here: BASE_IO is
# the utilities and the file formats (util, DEFLATE, JSON, NBT), BASE adds the maths, the CPU dispatch with its vector
# kernels and the memory profiler.
BASE_IO="src/util.c src/compress.c src/json.c src/nbt.c"
BASE="$BASE_IO src/mathx.c src/cpu.c src/simd.c src/memprofile.c"

build_solo() {
	case $1 in
	core) $CC $CFLAGS tests/test_core.c $BASE_IO src/png.c src/zip.c \
		-o $T/test_core$EXE $DEPS_L -lpng -lz $SYS_NET -lm ;;
	net) $CC $CFLAGS tests/test_net.c src/net_protocol.c src/net_crypto.c src/net_socket.c src/net_dns.c \
		src/net_client.c src/net_play.c src/world.c src/region.c src/block.c src/tileentity.c \
		src/entity_net.c src/datafix.c src/net_fml.c $BASE \
		-o $T/test_net$EXE $SYS_NET $DEPS_L $SYS_CRYPTO -lz -lm ;;
	gen) $CC $CFLAGS tests/test_gen.c src/gen.c src/gen_noise.c src/gen_layer.c src/gen_biome.c src/gen_overworld.c \
		src/gen_carvers.c src/gen_features.c src/gen_structures.c src/gen_flat.c src/gen_hell.c src/gen_end.c \
		src/gen_pool.c src/zip.c src/datafix.c $BASE_IO src/mathx.c src/cpu.c src/simd.c \
		-o $T/test_gen$EXE $DEPS_L -lz $SYS_NET -lm ;;
	forge)
		# the Java 8 JDK the build uses (JAVA_HOME when that is one, else tools/jdk8u504-b01 or the system's)
		JH=$(sh tools/gen/findjdk.sh)
		if [ -z "$JH" ] || [ ! -f "$JH/include/jni.h" ]; then echo "forge: skipped (no Java 8 JDK: set JAVA_HOME)"; return 2; fi
		JINC="-I$JH/include"
		for o in win32 linux openbsd netbsd freebsd darwin; do [ -d "$JH/include/$o" ] && JINC="$JINC -I$JH/include/$o"; done
		$CC $CFLAGS -DFORGE $JINC tests/test_forge.c src/forge/forge_main.c src/forge/forge_jvm.c src/util.c src/nbt.c \
			src/compress.c -o $T/test_forge$EXE $DEPS_L -lz $SYS_NET -lm ;;
	particles) $CC $CFLAGS tests/test_particles.c src/particles.c src/world.c src/region.c src/block.c \
		src/zip.c src/png.c src/blocks_liquids.c src/ultrafps.c $BASE \
		src/render_gl.c -o $T/test_particles$EXE $SYS_GL $DEPS_L -lpng -lz -lm ;;
	render_chunks) $CC $CFLAGS tests/test_render_chunks.c src/render_util.c src/render_colors.c src/render_block.c \
		src/render_chunks.c src/world.c src/region.c src/block.c src/zip.c \
		src/png.c src/blocks_liquids.c src/datafix.c src/ultrafps.c $BASE src/render_gl.c \
		src/render_terrain_glsl.c \
		-o $T/test_render_chunks$EXE $SYS_GL $DEPS_L -lpng -lz -lm ;;
	sound_mix)
		$CC $CFLAGS tests/test_sound_mix.c src/sound.c src/vorbis.c $AUDIO_SRC src/options.c src/assets.c \
		src/zip.c src/png.c src/ultrafps.c $BASE \
		-o $T/test_sound_mix$EXE $SYS_GL $AUDIO_LIB $DEPS_L -lvorbisfile -lvorbis -logg -lpng -lz -lm ;;
	ultrafps) $CC $CFLAGS tests/test_ultrafps.c src/ultrafps.c src/memprofile.c src/util.c -o $T/test_ultrafps$EXE $SYS_NET -lm ;;
	png)
		if [ -f build/deps/lib/libspng.a ]; then
			$CC $CFLAGS -Ibuild/deps/include -DSC_HAVE_SPNG -DSC_HAVE_LIBDEFLATE tests/test_png.c src/util.c \
				src/compress.c src/zip.c -o $T/test_png$EXE -Lbuild/deps/lib $DEPS_L -lspng -lz-ng -ldeflate \
				-lpng -lz $SYS_NET -lm
		else
			echo "png: skipped (no build/deps; \"make fastlibs\")"; return 2
		fi ;;
	deflate)
		if [ -f build/deps/lib/libdeflate.a ]; then
			$CC $CFLAGS -DSC_HAVE_LIBDEFLATE -Ibuild/deps/include tests/test_deflate.c src/util.c \
				-o $T/test_deflate$EXE -Lbuild/deps/lib -ldeflate $DEPS_L -lz $SYS_NET -lm
		else
			$CC $CFLAGS tests/test_deflate.c src/util.c -o $T/test_deflate$EXE $DEPS_L -lz $SYS_NET -lm
		fi ;;
	tty_input) $CC $CFLAGS tests/test_tty_input.c src/util.c -o $T/test_tty_input$EXE $SYS_NET -lm ;;
	gl_soft) $CC $CFLAGS -Isrc/soft tests/test_gl_soft.c src/gl_soft.c src/cpu.c src/util.c \
		-o $T/test_gl_soft$EXE $SYS_NET -lm ;;
	*) echo "unknown suite $1"; return 1 ;;
	esac
}

# forgefix: the Forge layer's data fixer bridge end to end, in the client run headless three times over one world
# (java/testmods/fixtest): saved by a mod at data version 1, opened with the mod at 2 (its ModFixs fixes run on the
# chunks, level.dat, the player and an item: a stick becomes a diamond), opened again at 2 (nothing runs: the second
# run wrote ForgeDataVersion {fixtest: 2}). Beside it in the first run, java21test.jar - hellomod.jar with its class
# files made Java 21's (version 65) - is refused whole with its reason, as the layer runs on Java 8 (SkippedJars), and
# none of its mods loads. Skipped without the full shim, the test mod or a client built with the Forge layer in
# (FORGE=yes).
forgefix_run() {
	gd=build/tmp/forgefix
	asan_client
	exe=$CLIENT
	if [ ! -f build/testmods/fixtest.jar ] || [ ! -f build/slopcraft-forge.jar ] || [ ! -f src/forge/forge_ext.o ] || [ ! -x "$exe" ]; then
		echo "forgefix: skipped (needs a client built with FORGE=yes and the full shim: build/testmods/fixtest.jar)"; return 0
	fi
	rm -rf "$gd"; mkdir -p "$gd/mods" "$gd/config"
	cp build/testmods/fixtest.jar "$gd/mods/" || return 1
	root=$(pwd -W 2>/dev/null || pwd)
	printf 'jar=%s/build/slopcraft-forge.jar\n' "$root" > "$gd/slopcraft-forge.txt"
	# the sticks: a script's "cmd" with cheats on (the integrated server checks the player's own permission)
	printf '5 cheats 1\n30 cmd /give @p minecraft:stick 3\n' > "$gd/give.txt"
	# a jar built for Java 21, for the first run only: hellomod's, its class files' major version (bytes 6 and 7) made 65
	j21=
	JH=$(sh tools/gen/findjdk.sh)
	if [ -n "$JH" ] && [ -f build/testmods/hellomod.jar ]; then
		case "$JH" in /*|?:*) ;; *) JH="$ROOT/$JH" ;; esac
		mkdir -p "$gd/j21"
		(cd "$gd/j21" && "$JH/bin/jar" xf "$ROOT/build/testmods/hellomod.jar") || return 1
		mv "$gd/j21/META-INF/MANIFEST.MF" "$gd/j21.mf"
		for c in $(find "$gd/j21" -name '*.class'); do printf '\101' | dd of="$c" bs=1 seek=7 conv=notrunc 2>/dev/null; done
		"$JH/bin/jar" cfm "$gd/mods/java21test.jar" "$gd/j21.mf" -C "$gd/j21" . || return 1
		j21=1
	else
		echo "forgefix: no Java 8 JDK or hellomod.jar: the Java 21 jar check is skipped"
	fi
	for phase in 1 2 3; do
		echo $phase > "$gd/config/fixtest-phase.txt"
		if [ $phase = 1 ]; then
			$exe --root . --gamedir "$gd" --new-world fixw 12345 --script "$gd/give.txt" --frames 400 --no-show \
				> "$gd/run$phase.log" 2>&1
		else
			$exe --root . --gamedir "$gd" --world fixw --frames 400 --no-show > "$gd/run$phase.log" 2>&1
		fi
		rc=$?
		[ $rc -eq 0 ] || { echo "FAIL forgefix: phase $phase exited with $rc (see $gd/run$phase.log)"; return 1; }
		rm -f "$gd/mods/java21test.jar"
	done
	out="$gd/config/fixtest.txt"
	f=0
	if [ -n "$j21" ]; then
		grep -q 'java21test.jar is compiled for Java 21 (class file version 65' "$gd/run1.log" ||
			{ echo "FAIL forgefix: the Java 21 jar was not refused with its reason (see $gd/run1.log)"; f=1; }
		if grep -q 'mod hellomod\|hellomod@' "$gd/run1.log"; then echo "FAIL forgefix: the refused jar's mod was loaded"; f=1; fi
	fi
	chunks2=$(grep -c '^phase 2 chunk ' "$out")
	echo "forgefix: phase 2 fixed $chunks2 chunk(s); $(grep '^phase 2 inventory' "$out")"
	[ "$chunks2" -gt 0 ] || { echo "FAIL forgefix: no chunk saved at fixtest 1 was fixed when the mod's version was 2"; f=1; }
	grep -q '^phase 2 level fixw' "$out" || { echo "FAIL forgefix: the LEVEL fix did not run on level.dat"; f=1; }
	grep -q '^phase 2 player' "$out" || { echo "FAIL forgefix: the PLAYER fix did not run on the player"; f=1; }
	grep -q '^phase 2 item stick' "$out" || { echo "FAIL forgefix: the ITEM_INSTANCE fix did not reach the player's stick"; f=1; }
	grep -q '^phase 2 inventory diamonds=3 sticks=0' "$out" || { echo "FAIL forgefix: the player does not hold the fixed item"; f=1; }
	if grep -q '^phase 3 \(level\|player\|item\)' "$out"; then
		echo "FAIL forgefix: level.dat or the player saved at fixtest 2 was fixed again (ForgeDataVersion not written)"; f=1
	fi
	# a chunk is written again only when it changed (Chunk.needsSaving), so one the second run only read - or never
	# loaded, which on a slow machine depends on how far each run got - keeps fixtest 1 and is fixed in the third,
	# as in Forge. One the second run wrote (ChunkDataEvent.Save, logged by the mod) has ForgeDataVersion
	# {fixtest: 2} and must not meet the fix again.
	chunks3=$(grep -c '^phase 3 chunk ' "$out")
	saved2=$(grep -c '^phase 2 saved ' "$out")
	grep '^phase 2 saved ' "$out" | sed 's/^phase 2 saved //' | sort -u > "$gd/s2"
	grep '^phase 3 chunk ' "$out" | sed 's/^phase 3 chunk //' | sort -u > "$gd/c3"
	again=$(comm -12 "$gd/s2" "$gd/c3" | wc -l)
	echo "forgefix: phase 2 saved $saved2 chunk(s); phase 3 fixed $chunks3, $again of them saved at fixtest 2"
	[ "$saved2" -gt 0 ] || { echo "FAIL forgefix: the second run saved no chunk (ChunkDataEvent.Save)"; f=1; }
	if [ "$again" -ne 0 ]; then echo "FAIL forgefix: chunks saved at fixtest 2 were fixed again"; f=1; fi
	grep -q '^phase 3 inventory diamonds=3' "$out" || { echo "FAIL forgefix: the third run did not see the fixed item"; f=1; }
	[ $f -eq 0 ] && echo "forgefix: ok"
	return $f
}

# screentest: the Forge layer's view of the engine's own screens and HUD, and the two front ends' one event bus, in
# the client run headless over a new world with java/testmods/screentest (a Forge mod) and tests/screentest/screenlua
# (a Lua mod) in one game dir, driven by tests/screentest/script.txt: the pause menu's InitGuiEvent (Pre with an empty
# list, Post with vanilla's six buttons) and ActionPerformedEvent (Options' Pre cancelled once, a relabelled Back to
# Game), the wither's BossInfo, PotentialSpawns; [forgegui2] the options screen's sliders and option buttons in its
# buttonList, a slider's Pre with setButton to the mod's button (Post with that button), Video Settings' Pre with
# setButton to the mod's button of Done's id (the screen acts on it: back to the pause menu, a third InitGuiEvent);
# [forgegui3] the mod's own buttons' presses reaching the pause menu's actionPerformed (its button of Back to Game's
# id closes the menu; setButton(Options) for its other one opens the options), GuiBeacon's buttons (confirm and
# cancel in InitGuiEvent.Post, the power buttons in the same list later, one moved by a handler and pressed there: the
# list cleared and made again, the mod's button gone; cancel - a beacon over a one-level pyramid before the player,
# right-clicked); [forgegui4] two mod's buttons over the FOV slider, pressed after it in the list's order; [forgegui5] a
# mod's button under the one that closes the pause menu, after it in the list: its Pre for the old screen object and
# its list (game.c screen_event_screen, forge_ext.c GSE_OLD, Guis.java pressView), no Post; and each mod's chunk
# ticket's ForceChunkEvent / UnforceChunkEvent seen by the other kind of mod.
screentest_run() {
	gd=build/tmp/screentest
	asan_client
	exe=$CLIENT
	if [ ! -f build/testmods/screentest.jar ] || [ ! -f build/slopcraft-forge.jar ] || [ ! -f src/forge/forge_ext.o ] || [ ! -x "$exe" ]; then
		echo "screentest: skipped (needs a client built with FORGE=yes and the full shim: build/testmods/screentest.jar)"; return 0
	fi
	[ "$HAVE_LUA" = 1 ] || { echo "screentest: skipped (the build has no LuaJIT: no -DSC_HAVE_LUA in build/.mode)"; return 0; }
	rm -rf "$gd"; mkdir -p "$gd/mods/screenlua" "$gd/config"
	cp build/testmods/screentest.jar "$gd/mods/" || return 1
	cp tests/screentest/screenlua/mod.json tests/screentest/screenlua/init.lua "$gd/mods/screenlua/" || return 1
	root=$(pwd -W 2>/dev/null || pwd)
	printf 'jar=%s/build/slopcraft-forge.jar\n' "$root" > "$gd/slopcraft-forge.txt"
	$exe --root . --gamedir "$gd" --new-world stw 12345 --script tests/screentest/script.txt --frames 2000 --no-show \
		> "$gd/run.log" 2>&1
	rc=$?
	[ $rc -eq 0 ] || { echo "FAIL screentest: the client exited with $rc (see $gd/run.log)"; return 1; }
	out="$gd/config/screentest.txt"
	[ -f "$out" ] || { echo "FAIL screentest: no $out (see $gd/run.log)"; return 1; }
	f=0
	want() { # line pattern, what it shows
		grep -q "$1" "$out" || { echo "FAIL screentest: $2 (no \"$1\" in $out)"; f=1; }
	}
	want '^init.pre 0$' "InitGuiEvent.Pre for the pause menu before initGui, with an empty list"
	want '^init.post 6 ' "InitGuiEvent.Post with the pause menu's six buttons"
	want '^action.pre 0 ' "ActionPerformedEvent.Pre for Options"
	want '^action.pre 4 Resume!$' "ActionPerformedEvent.Pre for the relabelled Back to Game"
	want '^boss Wither ' "RenderGameOverlayEvent.BossInfo for the wither's bar"
	want '^spawns MONSTER [0-9]* zombie=1$' "WorldEvent.PotentialSpawns' monster list"
	want '^force screentest 20 20$' "the Forge mod's own ticket's ForceChunkEvent"
	want '^unforce screentest 20 20$' "the Forge mod's own ticket's UnforceChunkEvent"
	want '^force screenlua 30 30$' "the Lua mod's ticket's ForceChunkEvent on the Forge bus"
	want '^unforce screenlua 30 30$' "the Lua mod's ticket's UnforceChunkEvent on the Forge bus"
	want '^options.post 12 2 true$' "GuiOptions' buttonList: twelve buttons, the FOV slider (id 2) first, Done in it"
	want '^options.pre 2 ' "ActionPerformedEvent.Pre for the FOV slider"
	want '^options.post.action 301 M301$' "ActionPerformedEvent.Post with the mod's button setButton picked"
	want '^options.pre 101 ' "ActionPerformedEvent.Pre for Video Settings"
	if grep -q '^action.post 0' "$out" || grep -q '^options.post.action 200' "$out" || grep -q '^action.post 4' "$out" ||
		grep -q '^action.post 99' "$out" || grep -q '^beacon.post -2' "$out" || grep -q '^action.post 98' "$out"; then
		echo "FAIL screentest: a Post after the screen was gone"; f=1
	fi
	n=$(grep -c '^init.pre 0$' "$out")
	[ "$n" -eq 4 ] || { echo "FAIL screentest: $n pause menus (want 4: the third after setButton(the mod's button of Done's id), the fourth after its Mod4 closed one)"; f=1; }
	follows() { # line, the line that must follow it, what it shows
		[ "$(grep -A1 -x -- "$1" "$out" | sed -n 2p)" = "$2" ] || { echo "FAIL screentest: $3 (\"$1\" not followed by \"$2\" in $out)"; f=1; }
	}
	follows 'action.pre 4 Mod4' 'open null' "the mod's button of Back to Game's id: the pause menu's actionPerformed closes it"
	# [forgegui4] the mod's two buttons over the FOV slider: each its Pre and Post after the slider's, in the list's order
	follows 'options.post.action 301 M301' 'options.pre 302 M302' "the first mod's button under the slider's press after it"
	follows 'options.pre 302 M302' 'options.post.action 302 M302' "ActionPerformedEvent.Post for the first mod's button under the press"
	follows 'options.post.action 302 M302' 'options.pre 303 M303' "the second mod's button under the press after the first"
	follows 'options.pre 303 M303' 'options.post.action 303 M303' "ActionPerformedEvent.Post for the second mod's button under the press"
	follows 'action.pre 99 Mine' 'open GuiOptions' "setButton(Options) for the mod's button: the pause menu opens the options"
	# [forgegui5] Late under Mod4: the loop goes on over the closed pause menu - Pre with the old screen and its list
	[ "$(grep -A2 -x -- 'action.pre 4 Mod4' "$out" | sed -n 3p)" = 'action.pre 98 Late' ] ||
		{ echo "FAIL screentest: the mod's button under Mod4 not pressed after the menu closed (no \"action.pre 98 Late\" after \"open null\")"; f=1; }
	follows 'action.pre 98 Late' 'late.pre true true true null' "Late's Pre: the old pause menu and its list's buttons, mc.currentScreen null"
	# FML's OpenGui (/screentestgui: EntityPlayer.openGui with a container) goes through displayGuiScreen on the
	# client, so GuiOpenEvent sees the mod's screen - once, not again for the engine's container screen under it
	n=$(grep -c '^open GuiBox$' "$out")
	[ "$n" = 1 ] || { echo "FAIL screentest: GuiOpenEvent for the OpenGui screen GuiBox seen $n times, not once"; f=1; }
	# and a Container with no slots at all (/screentestgui empty), which FML opens like any other: the server's
	# window, then the client's screen (Escape then closes it: a fifth pause menu would be counted above)
	want '^server.empty true true$' "a Container with no slots opened by EntityPlayer.openGui (the player's openContainer, with a window id)"
	n=$(grep -c '^open GuiEmpty$' "$out")
	[ "$n" = 1 ] || { echo "FAIL screentest: GuiOpenEvent for the slotless OpenGui screen GuiEmpty seen $n times, not once"; f=1; }
	want '^beacon.init 2 -1 -2$' "GuiBeacon's InitGuiEvent.Post: confirm (-1) and cancel (-2)"
	want '^beacon.draw 9 -1 -2 100 101 102 103 104 105 70$' "GuiBeacon's power buttons in the list InitGuiEvent handed over (no primary yet: no level II one)"
	want '^beacon.pre 70 9$' "ActionPerformedEvent.Pre for the mod's button on the beacon"
	want '^beacon.post 70 9$' "ActionPerformedEvent.Post for the mod's button on the beacon"
	want '^beacon.pre 101 9$' "the power button pressed where the handler moved it"
	want '^beacon.post 101 9$' "the power chosen: the list made again without the mod's button, with Haste at level II"
	want '^beacon.pre -2 9$' "ActionPerformedEvent.Pre for the beacon's cancel"

	for l in 'screenlua: force screentest 20 20' 'screenlua: unforce screentest 20 20' 'screenlua: force screenlua 30 30' \
		'screenlua: unforce screenlua 30 30'; do
		grep -q "$l" "$gd/run.log" || { echo "FAIL screentest: the Lua handler did not see \"$l\" (see $gd/run.log)"; f=1; }
	done
	echo "screentest: $(wc -l < "$out") lines in config/screentest.txt"
	[ $f -eq 0 ] && echo "screentest: ok"
	return $f
}

# fluidmix: one FluidRegistry, one universal bucket and one event bus for both front ends, in the client run headless
# over a new world with java/testmods/fluidmix (a Forge mod: "jfluid" with a bucket, the universal bucket enabled
# in its static initialiser) and tests/fluidmix/fluidmixlua (a Lua mod: "lfluid" with a bucket) in one game dir:
# (a) FluidEvent both ways - the Java FluidTank's FluidFillingEvent / FluidDrainingEvent heard by the Lua handlers
# (its fluid's tag across), the Lua tank's heard by the Forge mod's @SubscribeEvent with no tank; (b) one
# forge:bucketfilled - the registry's entry is ForgeModContainer.universalBucket, with its name and number, saved as
# itself - filled with either mod's fluid from either side; (c) the Lua fluid from Java: FluidRegistry.getFluid with
# its properties and owner, FluidUtil.getFluidContained of its filled bucket, a Java FluidTank taking it; (d) the Java
# fluid from Lua: sc.fluids.get, its bucket, a Lua tank taking it. Skipped without the full shim, the test mod, a
# client built with the Forge layer in (FORGE=yes) or LuaJIT.
# simd: every vector kernel of src/simd.c against its portable C on random inputs (tests/test_simd.c) - first the
# versions this machine runs (SSE2/SSSE3/AVX on x86_64, NEON on arm64, RVV on riscv64 with V); then the NEON and RVV
# versions again, compiled with portable C models of their intrinsics (tests/simd_emul: -DSC_SIMD_EMUL_NEON, and
# -DSC_SIMD_EMUL_RVV at three vector lengths), so that on an x86_64 build machine the arm64 and riscv64 code still
# runs; and gl_soft.c's vector path the same two ways, against its portable C (tests/test_gl_soft.c). The models are
# plain C, so they run on any machine.
simd_run() {
	f=0
	K="tests/test_simd.c src/simd.c src/cpu.c src/util.c"
	G="-Isrc/soft tests/test_gl_soft.c src/gl_soft.c src/cpu.c src/util.c"
	$CC $CFLAGS $K -o $T/test_simd$EXE $SYS_NET -lm || return 1
	./$T/test_simd$EXE || f=1
	for m in neon rvv:128 rvv:256 rvv:1024; do
		case $m in
		neon) def=-DSC_SIMD_EMUL_NEON; tag=neon ;;
		*) def="-DSC_SIMD_EMUL_RVV -DSC_EMUL_VLEN=${m#rvv:}"; tag=rvv${m#rvv:} ;;
		esac
		$CC $CFLAGS $def -Itests/simd_emul $K -o $T/test_simd_$tag$EXE $SYS_NET -lm || { f=1; continue; }
		./$T/test_simd_$tag$EXE > $T/test_simd_$tag.out; rc=$?
		grep -v ' 0 differ$' $T/test_simd_$tag.out; [ $rc -eq 0 ] || f=1
	done
	for m in neon rvv; do
		case $m in
		neon) def=-DSC_SIMD_EMUL_NEON ;;
		rvv) def=-DSC_SIMD_EMUL_RVV ;;
		esac
		$CC $CFLAGS $def -Itests/simd_emul $G -o $T/test_gl_soft_$m$EXE $SYS_NET -lm || { f=1; continue; }
		./$T/test_gl_soft_$m$EXE > $T/test_gl_soft_$m.out; rc=$?
		grep -v ' 0 bytes differ$' $T/test_gl_soft_$m.out; [ $rc -eq 0 ] || f=1
	done
	return $f
}

fluidmix_run() {
	gd=build/tmp/fluidmix
	asan_client
	exe=$CLIENT
	if [ ! -f build/testmods/fluidmix.jar ] || [ ! -f build/slopcraft-forge.jar ] || [ ! -f src/forge/forge_ext.o ] || [ ! -x "$exe" ]; then
		echo "fluidmix: skipped (needs a client built with FORGE=yes and the full shim: build/testmods/fluidmix.jar)"; return 0
	fi
	[ "$HAVE_LUA" = 1 ] || { echo "fluidmix: skipped (the build has no LuaJIT: no -DSC_HAVE_LUA in build/.mode)"; return 0; }
	rm -rf "$gd"; mkdir -p "$gd/mods/fluidmixlua" "$gd/config"
	cp build/testmods/fluidmix.jar "$gd/mods/" || return 1
	cp tests/fluidmix/fluidmixlua/mod.json tests/fluidmix/fluidmixlua/init.lua "$gd/mods/fluidmixlua/" || return 1
	root=$(pwd -W 2>/dev/null || pwd)
	printf 'jar=%s/build/slopcraft-forge.jar\n' "$root" > "$gd/slopcraft-forge.txt"
	$exe --root . --gamedir "$gd" --new-world fmw 12345 --script tests/fluidmix/script.txt --frames 3000 --no-show \
		> "$gd/run.log" 2>&1
	rc=$?
	[ $rc -eq 0 ] || { echo "FAIL fluidmix: the client exited with $rc (see $gd/run.log)"; return 1; }
	out="$gd/config/fluidmix.txt"
	[ -f "$out" ] || { echo "FAIL fluidmix: no $out (see $gd/run.log)"; return 1; }
	f=0
	if grep -q '^bad ' "$out"; then grep '^bad ' "$out" | sed 's/^/FAIL fluidmix: java: /'; f=1; fi
	if grep -q 'fluidmixlua: bad ' "$gd/run.log"; then grep 'fluidmixlua: bad ' "$gd/run.log" | sed 's/^.*fluidmixlua: /FAIL fluidmix: lua: /'; f=1; fi
	want() { # file, line pattern, what it shows
		grep -q "$2" "$1" || { echo "FAIL fluidmix: $3 (no \"$2\" in $1)"; f=1; }
	}
	for c in c.getFluid c.properties c.bucketFluid c.owner c.getFluidContained c.tank c.tankNBT b.enabled b.instance \
		b.registry b.one b.name b.saved b.fill.jfluid b.fill.lfluid b.filledBucket.jfluid b.filledBucket.lfluid; do
		want "$out" "^ok $c\$" "the Forge mod's check $c"
	done
	for c in d.get d.properties d.registered d.hasBucket d.tank d.getFluidContained b.enabled b.bucketItem.jfluid \
		b.bucketItem.lfluid b.fill.jfluid b.fill.lfluid e.blockColor e.itemColor e.vanilla; do
		want "$gd/run.log" "fluidmixlua: ok $c\$" "the Lua mod's check $c"
	done
	want "$out" '^heard filling jfluid 1000 1000 10 70 10 java tag=javatag world=0$' "the Java tank's own FluidFillingEvent"
	want "$out" '^heard filling lfluid 500 500 5 70 5 null tag=luatag world=0$' "the Lua tank's FluidFillingEvent on Forge's bus"
	want "$out" '^heard draining lfluid 300 200 5 70 5 null tag=luatag world=0$' "the Lua tank's FluidDrainingEvent on Forge's bus"
	want "$gd/run.log" 'fluidmixlua: heard filling jfluid 1000 1000 10 70 10 tank=nil tag=javatag$' "the Java tank's FluidFillingEvent for the Lua handlers"
	want "$gd/run.log" 'fluidmixlua: heard draining jfluid 700 300 10 70 10 tank=nil tag=javatag$' "the Java tank's FluidDrainingEvent for the Lua handlers"
	want "$gd/run.log" 'fluidmixlua: heard filling lfluid 500 500 5 70 5 tank=lua tag=luatag$' "the Lua tank's own FluidFillingEvent"
	n=$(grep -c '^heard ' "$out")
	[ "$n" -eq 4 ] || { echo "FAIL fluidmix: the Forge mod heard $n FluidEvents (want 4: its own two and the Lua tank's two)"; f=1; }
	n=$(grep -c 'fluidmixlua: heard ' "$gd/run.log")
	[ "$n" -eq 4 ] || { echo "FAIL fluidmix: the Lua mod heard $n FluidEvents (want 4)"; f=1; }
	want "$out" '^done$' "the Forge mod's tick 60"
	echo "fluidmix: $(grep -c '^ok ' "$out") Java checks, $(grep -c 'fluidmixlua: ok ' "$gd/run.log") Lua checks passed"
	[ $f -eq 0 ] && echo "fluidmix: ok"
	return $f
}

# forgetty: the Forge layer in the terminal front end - build/slopcraft-tty as "make tty" last built it (this script
# builds nothing of the client), run with its picture going into a file rather than a terminal, over a new world with
# java/testmods/coppercraft (an ordinary Forge mod: a block, items, a GUI) and java/testmods/screentest (which writes
# every GuiOpenEvent to config/screentest.txt), driven by tests/forgetty/script.txt: the mod loads and gives the engine
# its blocks and items, /give and /setblock take its names, right-clicking its wand opens its Copper Forge screen,
# and frames were drawn. The screen is seen by what Escape does after the click: it closes a screen ("open null" in
# ScreenTest's log) instead of opening the pause menu (GuiIngameMenu) (screentest checks the
# GuiOpenEvent an FML screen gets). Skipped without a terminal build, the full shim or the
# two test mods, with ASAN=1 (there is no instrumented terminal build), and when the terminal build has no Forge layer
# (make FORGE=yes tty builds one).
forgetty_run() {
	gd=build/tmp/forgetty
	exe=./build/slopcraft-tty$EXE
	[ -z "$ASAN" ] || { echo "forgetty: skipped (ASAN=1: there is no instrumented terminal build)"; return 0; }
	if [ ! -x "$exe" ] || [ ! -f build/testmods/coppercraft.jar ] || [ ! -f build/testmods/screentest.jar ] ||
	   [ ! -f build/slopcraft-forge.jar ]; then
		echo "forgetty: skipped (needs make FORGE=yes tty with the full shim: $exe, build/testmods/coppercraft.jar)"; return 0
	fi
	rm -rf "$gd"; mkdir -p "$gd/mods" "$gd/config"
	cp build/testmods/coppercraft.jar build/testmods/screentest.jar "$gd/mods/" || return 1
	root=$(pwd -W 2>/dev/null || pwd)
	printf 'jar=%s/build/slopcraft-forge.jar\n' "$root" > "$gd/slopcraft-forge.txt"
	$exe --root . --gamedir "$gd" --new-world ftty 12345 --script tests/forgetty/script.txt --frames 1000 --tty-size 80x24 \
		< /dev/null > "$gd/run.out" 2> "$gd/run.log"
	rc=$?
	if grep -q 'no Forge layer' "$gd/run.log"; then
		echo "forgetty: skipped ($exe has no Forge layer: make FORGE=yes tty)"; return 0
	fi
	[ $rc -eq 0 ] || { echo "FAIL forgetty: the terminal client exited with $rc (see $gd/run.log)"; return 1; }
	f=0
	need() { # file pattern, what it shows
		grep -q "$2" "$1" || { echo "FAIL forgetty: $3 (no \"$2\" in $1)"; f=1; }
	}
	need "$gd/run.log" 'forge:   coppercraft 1.0.0 (Coppercraft): loaded' "the Forge mod loaded"
	need "$gd/run.log" 'forge: gave the engine [1-9][0-9]* block(s), [1-9][0-9]* item(s)' "its blocks and items reached the engine"
	need "$gd/run.log" 'Given \[Copper Wand\]' "/give took the mod's item"
	need "$gd/run.log" 'Block placed' "/setblock took the mod's block"
	st=$gd/config/screentest.txt
	if [ ! -f "$st" ] || grep -q '^open GuiIngameMenu' "$st" || [ "$(sed -n '$p' "$st")" != "open null" ] ||
	   [ "$(grep -c '^open null$' "$st")" -lt 2 ]; then
		echo "FAIL forgetty: Escape after the wand did not close the mod's Copper Forge screen (see $st)"; f=1
	fi
	frames=$(sed -n 's/.*platform: \([0-9]*\) frames.*/\1/p' "$gd/run.log")
	[ "${frames:-0}" -gt 0 ] && [ -s "$gd/run.out" ] || { echo "FAIL forgetty: no frames drawn (see $gd/run.log)"; f=1; }
	echo "forgetty: $frames frames, $(wc -c < "$gd/run.out" | tr -d ' ') bytes of escape sequences"
	[ $f -eq 0 ] && echo "forgetty: ok"
	return $f
}

# vehicles: after test_vehicles, the example mod in the game - the client run headless over a new world with
# tests/vehicles/drive.txt: the sedan spawned, entered with a right-click and driven with the movement keys, the plane
# flown off a runway with the mod's throttle key; read back from the /vehicles state lines the script asks for
vehicles_drive() {
	gd=build/tmp/vehiclesgame
	asan_client
	exe=$CLIENT
	[ -x "$exe" ] || { echo "vehicles: no client to drive in (make): the scripted run is skipped"; return 0; }
	rm -rf "$gd"; mkdir -p "$gd/mods" "$gd/config"
	cp -r docs/examples/mods/vehicles "$gd/mods/" || return 1
	$exe --root . --gamedir "$gd" --new-world vdrive 4242 --script tests/vehicles/drive.txt --frames 400000 --no-show \
		> "$gd/run.log" 2>&1 || { echo "FAIL vehicles: the scripted run exited with $? (see $gd/run.log)"; return 1; }
	grep '\[CHAT\] id=' "$gd/run.log" | sed 's/.*\[CHAT\] //' > "$gd/states"
	f=0
	# key=value of the n-th state line of a type
	st() { grep "type=vehicles:$1 " "$gd/states" | sed -n "$2p" | tr ' ' '\n' | sed -n "s/^$3=//p"; }
	n=$(grep -c 'type=vehicles:car ' "$gd/states")
	[ "$n" -eq 4 ] || { echo "FAIL vehicles: $n states of the sedan (want 4; see $gd/run.log)"; return 1; }
	[ "$(st car 1 riders)" = 1 ] || { echo "FAIL vehicles: the right-click did not seat the player in the sedan"; f=1; }
	awk -v v="$(st car 2 forward)" 'BEGIN { exit !(v > 10) }' ||
		{ echo "FAIL vehicles: five seconds of W left the sedan at $(st car 2 forward) m/s"; f=1; }
	awk -v v="$(st car 3 speed)" 'BEGIN { exit !(v < 3) }' ||
		{ echo "FAIL vehicles: three seconds of S left the sedan at $(st car 3 speed) m/s"; f=1; }
	[ "$(st car 4 riders)" = 0 ] || { echo "FAIL vehicles: sneaking did not get the player out of the sedan"; f=1; }
	# (on its main wheels at least: where the frames are slow - ASAN=1 - the script's lines come later, the run is a
	# second longer and the nose wheel is already light at 34 m/s)
	[ "$(st plane 1 riders)" = 1 ] && [ "$(st plane 1 wheels)" -ge 2 ] 2>/dev/null ||
		{ echo "FAIL vehicles: the plane was not on its wheels with its pilot before the take-off run"; f=1; }
	awk -v t="$(st plane 1 throttle)" -v v="$(st plane 1 speed)" 'BEGIN { exit !(t > 0.99 && v > 20) }' ||
		{ echo "FAIL vehicles: R did not open the throttle (throttle $(st plane 1 throttle), $(st plane 1 speed) m/s)"; f=1; }
	awk -v w="$(st plane 3 wheels)" -v a="$(st plane 3 agl)" 'BEGIN { exit !(w == 0 && a > 3) }' ||
		{ echo "FAIL vehicles: the plane did not take off (wheels $(st plane 3 wheels), $(st plane 3 agl) m up)"; f=1; }
	echo "vehicles: in the game: the sedan at $(st car 2 forward) m/s after 5 s of W; the plane $(st plane 3 agl) m up at $(st plane 3 speed) m/s"
	[ $f -eq 0 ] && echo "vehicles: the scripted run: ok"
	return $f
}

run_one() { # suite
	s=$1
	spec=$(for f in $FULL; do case $f in "$s":*) echo "$f" ;; esac; done)
	if [ -n "$spec" ]; then
		where=$(echo "$spec" | cut -d: -f2)
		extra=$(echo "$spec" | cut -d: -f3)
		build_full "$s" "$extra"
		rc=$?
		[ $rc -eq 2 ] && return 0
		[ $rc -ne 0 ] && return 1
		if [ "$where" = build ]; then (cd build && ./$TB/test_$s$EXE ..); else ./$T/test_$s$EXE; fi
		rc=$?
		[ "$s" = vehicles ] && { vehicles_drive || rc=1; }
		return $rc
	elif [ "$s" = forgefix ]; then
		forgefix_run
	elif [ "$s" = screentest ]; then
		screentest_run
	elif [ "$s" = fluidmix ]; then
		fluidmix_run
	elif [ "$s" = forgetty ]; then
		forgetty_run
	elif [ "$s" = simd ]; then
		simd_run
	else
		build_solo "$s"
		rc=$?
		[ $rc -eq 2 ] && return 0
		[ $rc -ne 0 ] && return 1
		case $s in
		sound_mix) ./$T/test_sound_mix$EXE . ;;
		png) ./$T/test_png$EXE . ;;
		*) ./$T/test_$s$EXE ;;
		esac
	fi
}

SUMMARY=
FAILED=0
if [ -n "$ASAN" ]; then asan_objects || exit 1; fi
for s in "$@"; do
	log=$T/test_$s.log
	echo "==== $s"
	run_one "$s" >"$log" 2>&1
	rc=$?
	tail -3 "$log"
	SUMMARY="$SUMMARY
$s: rc=$rc $(grep -c 'FAIL' "$log") FAIL-lines"
	[ -z "$ASAN" ] || SUMMARY="$SUMMARY, $(grep -c 'ERROR: AddressSanitizer' "$log") AddressSanitizer report(s)"
	[ $rc -ne 0 ] && FAILED=1
done
echo "==== summary$SUMMARY"
exit $FAILED
