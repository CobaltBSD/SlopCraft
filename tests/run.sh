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
# Logs go to build/tmp/test_<suite>.log.
#
# Windows: the bundled llvm-mingw under tools/ and the libraries under tools/deps are used when present. Unix: cc and
# the system libraries, with each system's include and library directories, audio backend and threads library in
# place of the Windows ones. The suites that link the tree's objects link them against build/.libs when it is there:
# the link flags the Makefile used for the client those objects went into (the platform, the audio backend, LuaJIT
# and the speed libraries as the REQUIRE probe found them), so they need no guessing on any system.
#
# A suite whose prerequisite is missing says so and counts as skipped, not failed: mods and luareg without LuaJIT
# (the build's -DSC_HAVE_LUA, in build/.mode), forge without a JDK's jni.h, png without build/deps ("make fastlibs").
# None of the suites is Windows-only; what differs per system is only how they are linked.

cd "$(dirname "$0")/.." || exit 1
# pwd -P, not $PWD: under make (make check) PWD is a Windows path, C:/..., and a drive letter in a colon-separated
# PATH is two broken entries - the bundled toolchain would then not be found
ROOT=$(pwd -P)
mkdir -p build/tmp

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
	# as the Makefile's platform targets: where X11 and the packages live, the audio backend, and _POSIX_C_SOURCE
	# everywhere but OpenBSD, whose libc it would hide parts of
	posix="-D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE"
	case "$(uname -s)" in
	OpenBSD) DEPS_I="-I/usr/X11R6/include -I/usr/local/include"; DEPS_L="-L/usr/X11R6/lib -L/usr/local/lib"
		AUDIO_SRC=src/audio_sndio.c; AUDIO_LIB=-lsndio; SYS_DL= ;;
	NetBSD) DEPS_I="$posix -I/usr/X11R7/include -I/usr/pkg/include"
		DEPS_L="-L/usr/X11R7/lib -Wl,-R/usr/X11R7/lib -L/usr/pkg/lib -Wl,-R/usr/pkg/lib"
		AUDIO_SRC=src/audio_sndio.c; AUDIO_LIB=-lsndio; SYS_DL= ;;
	FreeBSD) DEPS_I="$posix -I/usr/local/include"; DEPS_L="-L/usr/local/lib"
		AUDIO_SRC=src/audio_alsa.c; AUDIO_LIB=-lasound; SYS_DL= ;;
	*) DEPS_I="$posix"; DEPS_L=
		AUDIO_SRC=src/audio_alsa.c; AUDIO_LIB=-lasound; SYS_DL=-ldl ;;   # dlopen: libdl before glibc 2.34
	esac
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

# The suites that link the whole engine: name, the directory they run in (build: "cd build && ./x .."; root:
# "./build/x"), and extra compile flags.
FULL="advancements:build blocks:build commands:build dispense:build dragon:build gui:build integration:build
items:build maps:build mobs:build physics:build tiles:build saves:root server:root skins:build mods:root:-DSC_HAVE_LUA
luareg:build luasys:build luafluid:build luastruct:build"
SOLO="core net gen forge particles render_chunks sound_mix ultrafps png deflate tty_input gl_soft"
ALL="$(for s in $FULL; do echo "$s" | cut -d: -f1; done | tr '\n' ' ')$SOLO"

if [ "$1" = "--list" ]; then echo "$ALL"; exit 0; fi
[ $# -eq 0 ] && set -- $ALL

objs() { ls src/[a-z]*.o src/forge/*.o src/tls/*.o 2>/dev/null | grep -v '^src/game\.o$'; }

GAME_NOMAIN=
game_nomain() {
	[ -n "$GAME_NOMAIN" ] && return 0
	GAME_NOMAIN=build/tmp/game_nomain_run.o
	$CC $CFLAGS -Dmain=slopcraft_game_main -c src/game.c -o $GAME_NOMAIN
}

# build_<suite> writes build/tmp/test_<suite>$EXE; run_<suite> runs it
build_full() { # suite extra-cflags
	if [ ! -f src/world.o ]; then echo "$1: no objects in src/ - run \"make\" first"; return 1; fi
	case $1 in
	mods|luareg) [ "$HAVE_LUA" = 1 ] || { echo "$1: skipped (the build has no LuaJIT: no -DSC_HAVE_LUA in build/.mode)"; return 2; } ;;
	esac
	game_nomain || return 1
	$CC $CFLAGS $2 tests/test_$1.c $(objs) $GAME_NOMAIN -o build/tmp/test_$1$EXE $ALL_LIBS
}

build_solo() {
	case $1 in
	core) $CC $CFLAGS tests/test_core.c src/util.c src/compress.c src/json.c src/nbt.c src/png.c src/zip.c \
		-o build/tmp/test_core$EXE $DEPS_L -lpng -lz $SYS_NET -lm ;;
	net) $CC $CFLAGS tests/test_net.c src/net_protocol.c src/net_crypto.c src/net_socket.c src/net_dns.c \
		src/net_client.c src/net_play.c src/world.c src/region.c src/block.c src/tileentity.c src/mathx.c src/util.c \
		src/json.c src/nbt.c src/compress.c src/entity_net.c src/datafix.c src/net_fml.c src/cpu.c \
		-o build/tmp/test_net$EXE $SYS_NET $DEPS_L $SYS_CRYPTO -lz -lm ;;
	gen) $CC $CFLAGS tests/test_gen.c src/gen.c src/gen_noise.c src/gen_layer.c src/gen_biome.c src/gen_overworld.c \
		src/gen_carvers.c src/gen_features.c src/gen_structures.c src/gen_flat.c src/gen_hell.c src/gen_end.c \
		src/gen_pool.c src/mathx.c src/util.c src/json.c src/nbt.c src/compress.c src/zip.c src/datafix.c src/cpu.c \
		-o build/tmp/test_gen$EXE $DEPS_L -lz $SYS_NET -lm ;;
	forge)
		JH=${JAVA_HOME:-$(ls -d tools/jdk-* 2>/dev/null | head -1)}
		[ -n "$JH" ] || JH=$(sh tools/gen/findjdk.sh 2>/dev/null)
		if [ -z "$JH" ] || [ ! -f "$JH/include/jni.h" ]; then echo "forge: skipped (no JDK: set JAVA_HOME)"; return 2; fi
		JINC="-I$JH/include"
		for o in win32 linux openbsd netbsd freebsd darwin; do [ -d "$JH/include/$o" ] && JINC="$JINC -I$JH/include/$o"; done
		$CC $CFLAGS -DFORGE $JINC tests/test_forge.c src/forge/forge_main.c src/forge/forge_jvm.c src/util.c src/nbt.c \
			src/compress.c -o build/tmp/test_forge$EXE $DEPS_L -lz $SYS_NET -lm ;;
	particles) $CC $CFLAGS tests/test_particles.c src/particles.c src/world.c src/region.c src/block.c src/mathx.c \
		src/util.c src/compress.c src/zip.c src/png.c src/json.c src/nbt.c src/blocks_liquids.c src/ultrafps.c src/cpu.c \
		src/render_gl.c -o build/tmp/test_particles$EXE $SYS_GL $DEPS_L -lpng -lz -lm ;;
	render_chunks) $CC $CFLAGS tests/test_render_chunks.c src/render_util.c src/render_colors.c src/render_block.c \
		src/render_chunks.c src/world.c src/region.c src/block.c src/mathx.c src/util.c src/compress.c src/zip.c \
		src/png.c src/json.c src/nbt.c src/blocks_liquids.c src/datafix.c src/ultrafps.c src/cpu.c src/render_gl.c \
		src/render_terrain_glsl.c \
		-o build/tmp/test_render_chunks$EXE $SYS_GL $DEPS_L -lpng -lz -lm ;;
	sound_mix)
		$CC $CFLAGS tests/test_sound_mix.c src/sound.c src/vorbis.c $AUDIO_SRC src/options.c src/assets.c src/util.c \
		src/zip.c src/compress.c src/json.c src/png.c src/nbt.c src/ultrafps.c src/mathx.c \
		-o build/tmp/test_sound_mix$EXE $SYS_GL $AUDIO_LIB $DEPS_L -lvorbisfile -lvorbis -logg -lpng -lz -lm ;;
	ultrafps) $CC $CFLAGS tests/test_ultrafps.c src/ultrafps.c src/util.c -o build/tmp/test_ultrafps$EXE $SYS_NET -lm ;;
	png)
		if [ -f build/deps/lib/libspng.a ]; then
			$CC $CFLAGS -Ibuild/deps/include -DSC_HAVE_SPNG -DSC_HAVE_LIBDEFLATE tests/test_png.c src/util.c \
				src/compress.c src/zip.c -o build/tmp/test_png$EXE -Lbuild/deps/lib $DEPS_L -lspng -lz-ng -ldeflate \
				-lpng -lz $SYS_NET -lm
		else
			echo "png: skipped (no build/deps; \"make fastlibs\")"; return 2
		fi ;;
	deflate)
		if [ -f build/deps/lib/libdeflate.a ]; then
			$CC $CFLAGS -DSC_HAVE_LIBDEFLATE -Ibuild/deps/include tests/test_deflate.c src/util.c \
				-o build/tmp/test_deflate$EXE -Lbuild/deps/lib -ldeflate $DEPS_L -lz $SYS_NET -lm
		else
			$CC $CFLAGS tests/test_deflate.c src/util.c -o build/tmp/test_deflate$EXE $DEPS_L -lz $SYS_NET -lm
		fi ;;
	tty_input) $CC $CFLAGS tests/test_tty_input.c src/util.c -o build/tmp/test_tty_input$EXE $SYS_NET -lm ;;
	gl_soft) $CC $CFLAGS -Isrc/soft tests/test_gl_soft.c src/gl_soft.c src/cpu.c src/util.c \
		-o build/tmp/test_gl_soft$EXE $SYS_NET -lm ;;
	*) echo "unknown suite $1"; return 1 ;;
	esac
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
		if [ "$where" = build ]; then (cd build && ./tmp/test_$s$EXE ..); else ./build/tmp/test_$s$EXE; fi
	else
		build_solo "$s"
		rc=$?
		[ $rc -eq 2 ] && return 0
		[ $rc -ne 0 ] && return 1
		case $s in
		sound_mix) ./build/tmp/test_sound_mix$EXE . ;;
		png) ./build/tmp/test_png$EXE . ;;
		*) ./build/tmp/test_$s$EXE ;;
		esac
	fi
}

SUMMARY=
FAILED=0
for s in "$@"; do
	log=build/tmp/test_$s.log
	echo "==== $s"
	run_one "$s" >"$log" 2>&1
	rc=$?
	tail -3 "$log"
	SUMMARY="$SUMMARY
$s: rc=$rc $(grep -c 'FAIL' "$log") FAIL-lines"
	[ $rc -ne 0 ] && FAILED=1
done
echo "==== summary$SUMMARY"
exit $FAILED
