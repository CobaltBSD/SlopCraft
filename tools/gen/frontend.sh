#!/bin/sh
# frontend.sh TARGET CC WIN_TOOLCHAIN EXE [WINDRES] - what the Makefile's platform targets need to know about this system,
# worked out once for all of them (the Makefile's FRONTEND fragment). Run from the project root with the target's
# name and three of the Makefile's macros. It prints shell assignments on stdout for the recipe to eval -
#
#	PATH='/c/.../tools/llvm-mingw-.../bin':"$PATH"; export PATH
#	compiler='clang'
#	out='build/slopcraft-headless.exe'
#	audio_obj='src/audio_win32.o'
#	...
#
# - and nothing else on stdout, because the caller evals all of it. Messages go to stderr; a target this system
# cannot build prints its reason there and exits non-zero, which stops the recipe.
#
# WHY THIS IS A FILE. Every front end used to work all of this out in its own recipe: the bundled toolchain put on
# PATH six times over, the compiler fallback four times, the Windows tools/deps paths four times and the uname case
# for the include paths and the audio backend in each of headless, server, tty and drm. The copies had to be kept
# the same by hand, and every one of them counted against the 8 kB a recipe may be under the make bundled with the
# Windows toolchain (see the note above MODE in the Makefile). tools/gen/arch.sh and forge.sh are files for the
# same reason.
#
# WHAT EACH TARGET GETS (every variable named is printed, empty when it does not apply):
#
#   all          target: the platform target for this system (uname -s), linux with a warning for one it does
#                not know
#   pgo          the bundled toolchain on PATH when it is there (on any system: a cross build from Unix with it)
#   unixcheck    the same on Windows only, and lua: the LuaJIT include flags check_openbsd_lua.c needs
#   windows      the bundled toolchain on PATH; compiler: CC, or clang, or gcc, whichever is on PATH first; out:
#                EXE with .exe; probe_cc, probe_flags, and dep_cflags, dep_ldflags and dep_dir for tools/deps; windres,
#                the resource compiler for the compiler's architecture (WINDRES, the 5th argument, unless that is the
#                plain x86_64 windres and the compiler builds for another: then <arch>-w64-mingw32-windres)
#   linux, freebsd, openbsd, netbsd
#                audio_obj and audio_lib (the backend and its library), os_flags and os_libs (where X11 and the
#                packages live, and the feature-test macros), probe_cc and probe_flags for the REQUIRE probe, and
#                dep_cflags and dep_ldflags, empty
#   headless     on Windows the toolchain, the compiler fallback and the .exe; everywhere compiler, out (EXE, or
#                build/slopcraft-headless for the default), audio_obj, audio_lib (with the system libraries the
#                front end links, -lm -lpthread on Unix), os_flags, probe_cc, probe_flags, dep_cflags, dep_ldflags,
#                and dl_lib (-ldl on Linux: the Forge layer dlopens the JVM, and dlopen is in libdl before glibc 2.34)
#   server       the same, with sys_libs (-lws2_32, or -lm -lpthread) in place of the audio backend, which the
#                server does not have
#   tty          the same as headless, without the probe's variables (tty-link has those) and with mesa
#                (tools/deps/mesa when "sh tools/deps/fetch.sh mesa" has put an EGL there, Windows only), dl_lib
#                (-ldl on Linux, for the libX11 platform_tty.c dlopens, and the JVM) and loc_lb (for tools/gen/curses.sh)
#   tty-link     dep_cflags, dep_ldflags and dep_dir
#   asan         tests/run.sh's ASAN=1 (AddressSanitizer): compiler (on Windows the bundled toolchain on PATH and the
#                compiler fallback, elsewhere CC), asan_flags (the compile and link flags) and asan_dll: on Windows
#                the runtime DLL every instrumented executable loads (clang's libclang_rt.asan_dynamic-<arch>.dll,
#                beside the compiler), which the caller copies next to each executable, as Windows looks for a DLL
#                there first; empty on Unix, where clang and gcc link the runtime in. A Windows compiler without it
#                (gcc, or a clang without compiler-rt) stops here, since nothing it built could run
#
# tools/deps is the x86_64 libraries' directory; a compiler for another architecture (aarch64-w64-mingw32-clang,
# Windows on arm64) gets tools/deps/<its triple> instead, where "make deps CC=..." builds them (tools/deps/fetch.sh).
#   drm          as headless, for Linux and OpenBSD only - anything else stops here - and with os_libs (and
#                dl_lib, -ldl on Linux, for the Forge layer's dlopen of the JVM)
#
# AUDIO=alsa or AUDIO=sndio in the environment picks the audio backend over the system's default, for every target
# that has one.
#
# Where each system keeps what is not in its base, which is most of what differs:
#
#   Linux      nothing to add; ALSA, and _POSIX_C_SOURCE because glibc hides parts of what the client uses without it
#   FreeBSD    X11 and every package (ALSA's port, libpng, libvorbis, LuaJIT) under /usr/local, which its run-time
#              linker already searches (ldconfig's hints), so only the compile and the link need telling
#   OpenBSD    the primary Unix target: X11 in /usr/X11R6, ports in /usr/local, audio through sndio, and a libc that
#              exposes what the client needs by default - _POSIX_C_SOURCE would hide parts of it
#   NetBSD     X11 in /usr/X11R7 and pkgsrc in /usr/pkg, neither on the run-time linker's default path, so each -L
#              comes with the -Wl,-R that records it in the binary (as pkgsrc's own builds do)
#
# The front ends that do not go through a platform target (headless, server, tty) take /usr/local on FreeBSD and
# OpenBSD and /usr/pkg on NetBSD (loc_cf and loc_lb below), and no X11 directory, since they link no X11.
target=$1
cc=$2
toolchain_dir=$3
exe=$4
windres=${5:-windres}

sys=`uname -s`
win=
case "$sys" in
MINGW*|MSYS*|CYGWIN*|Windows_NT) win=1 ;;
esac
posix='-D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE'

# a value as one single-quoted shell word, for the caller's eval
q() { printf '%s\n' "$1" | sed "s/'/'\\\\''/g; 1s/^/'/; \$s/\$/'/"; }
put() {
	for v in "$@"; do
		eval "val=\${$v}"
		printf '%s=%s\n' "$v" "$(q "$val")"
	done
}

# The bundled toolchain goes on PATH here rather than in the caller's shell, so that plain make is enough. The
# directory is resolved with cd + pwd, not with $PWD: make sets PWD to a Windows path (C:/...), and a drive letter
# in a colon-separated PATH is two broken entries. It is put on this script's PATH too, for find_cc.
toolchain() {
	t=`cd $toolchain_dir 2>/dev/null && pwd -P || :`
	[ -n "$t" ] || return 0
	PATH="$t:$PATH"; export PATH
	printf 'PATH=%s:"$PATH"; export PATH\n' "$(q "$t")"
}

# CC when it is on PATH, otherwise clang, otherwise gcc (Windows has no cc)
find_cc() {
	compiler=$cc
	command -v "$compiler" >/dev/null 2>&1 || compiler=clang
	command -v "$compiler" >/dev/null 2>&1 || compiler=gcc
}

dot_exe() { case "$out" in *.exe) ;; *) out="$out.exe" ;; esac; }

# The default name of a front end's executable: EXE as given, unless it is the Makefile's default
default_out() { out=$exe; [ "$out" != build/slopcraft ] || out=$1; }

# AUDIO= in the environment over the system's backend; $1 is what follows the backend's library on the link line
audio_env() {
	case "$AUDIO" in
	alsa)  audio_obj=src/audio_alsa.o;  audio_lib="-lasound$1" ;;
	sndio) audio_obj=src/audio_sndio.o; audio_lib="-lsndio$1" ;;
	esac
}

# Where a BSD keeps what is not in base, for headless, server and tty: /usr/local on FreeBSD and OpenBSD,
# pkgsrc's /usr/pkg on NetBSD - whose run-time linker does not search it, hence the -Wl,-R - and nothing on Linux
case "$sys" in
FreeBSD|OpenBSD) loc_cf=-I/usr/local/include; loc_lb=-L/usr/local/lib ;;
NetBSD) loc_cf=-I/usr/pkg/include; loc_lb='-L/usr/pkg/lib -Wl,-R/usr/pkg/lib' ;;
*) loc_cf=; loc_lb= ;;
esac

# The Windows libraries for compiler $1: tools/deps for x86_64, tools/deps/<triple> for another architecture
win_deps() {
	t=`"$1" -dumpmachine 2>/dev/null` || t=
	dep_dir=tools/deps
	case $t in x86_64-*|'') ;; *) dep_dir=tools/deps/$t ;; esac
	dep_cflags=-I$dep_dir/include; dep_ldflags=-L$dep_dir/lib
}

dep_cflags=; dep_ldflags=; dep_dir=
[ -z "$win" ] || win_deps "$cc"

case "$target" in
all)
	case "$sys" in
	MINGW*|MSYS*|CYGWIN*|Windows_NT) target=windows ;;
	Linux)   target=linux ;;
	FreeBSD) target=freebsd ;;
	OpenBSD) target=openbsd ;;
	NetBSD)  target=netbsd ;;
	*) target=linux
	   echo "make: $sys is not a system this Makefile knows; trying the Xlib + GLX + ALSA front" >&2
	   echo "      end. See the Makefile's header comment to pass the macros yourself." >&2 ;;
	esac
	put target ;;

pgo)
	toolchain ;;

unixcheck)
	if [ -n "$win" ]; then
		toolchain; lua=-Itools/deps/include
	else
		lua=`pkg-config --cflags luajit 2>/dev/null || :`
	fi
	put lua ;;

windows)
	# not gated on uname: "make windows" names the front end, cross builds included
	toolchain; find_cc
	out=$exe; dot_exe
	probe_cc=$compiler; probe_flags=
	win_deps "$compiler"
	# a resource object is for one machine, like any object: the arm64 compiler's comes from the arm64 windres
	case $dep_dir in
	tools/deps/*) a=`echo "$t" | sed 's/-.*//'`
		[ "$windres" != windres ] || ! command -v $a-w64-mingw32-windres >/dev/null 2>&1 || windres=$a-w64-mingw32-windres ;;
	esac
	put compiler out probe_cc probe_flags dep_cflags dep_ldflags dep_dir windres ;;

linux|freebsd|openbsd|netbsd)
	case "$target" in
	linux)
		audio_obj=src/audio_alsa.o; audio_lib=-lasound
		os_flags=$posix; os_libs= ;;
	freebsd)
		audio_obj=src/audio_alsa.o; audio_lib=-lasound
		os_flags="$posix -I/usr/local/include"; os_libs=-L/usr/local/lib ;;
	openbsd)
		audio_obj=src/audio_sndio.o; audio_lib=-lsndio
		os_flags='-I/usr/X11R6/include -I/usr/local/include'; os_libs='-L/usr/X11R6/lib -L/usr/local/lib' ;;
	netbsd)
		audio_obj=src/audio_sndio.o; audio_lib=-lsndio
		os_flags="$posix -I/usr/X11R7/include -I/usr/pkg/include"
		os_libs='-L/usr/X11R7/lib -Wl,-R/usr/X11R7/lib -L/usr/pkg/lib -Wl,-R/usr/pkg/lib' ;;
	esac
	audio_env ''
	compiler=$cc; probe_cc=$cc; probe_flags="$os_flags $os_libs"
	# named by the target, not by uname, so not the Windows tools/deps either
	dep_cflags=; dep_ldflags=
	put compiler audio_obj audio_lib os_flags os_libs probe_cc probe_flags dep_cflags dep_ldflags ;;

headless|server|tty)
	default_out build/slopcraft-$target
	compiler=$cc; mesa=
	if [ -n "$win" ]; then
		toolchain; find_cc; dot_exe; win_deps "$compiler"
		[ "$target" != tty ] || [ ! -f tools/deps/mesa/lib/libEGL.dll.a ] || mesa=tools/deps/mesa
		audio_obj=src/audio_win32.o; audio_lib='-lwinmm -lws2_32'; sys_libs=-lws2_32; os_flags=
	else
		case "$sys" in
		OpenBSD|NetBSD)
			audio_obj=src/audio_sndio.o; audio_lib="-lsndio -lm -lpthread $loc_lb"; os_flags=$loc_cf ;;
		*)
			audio_obj=src/audio_alsa.o; audio_lib="-lasound -lm -lpthread $loc_lb"; os_flags="$posix $loc_cf" ;;
		esac
		sys_libs="-lm -lpthread $loc_lb"
	fi
	probe_cc=$compiler; probe_flags=$os_flags
	dl_lib=; [ "$sys" != Linux ] || dl_lib=-ldl
	case "$target" in
	headless)
		audio_env " -lm -lpthread $loc_lb"
		put compiler out audio_obj audio_lib os_flags probe_cc probe_flags dep_cflags dep_ldflags dep_dir dl_lib ;;
	server)
		put compiler out sys_libs os_flags probe_cc probe_flags dep_cflags dep_ldflags dep_dir ;;
	tty)
		audio_env " -lm -lpthread $loc_lb"
		put compiler out mesa audio_obj audio_lib os_flags dl_lib loc_lb ;;
	esac ;;

tty-link)
	put dep_cflags dep_ldflags dep_dir ;;

asan)
	# -fno-omit-frame-pointer: the reports' stacks come from the frame chain (fast unwinding)
	asan_flags='-fsanitize=address -fno-omit-frame-pointer'
	asan_dll=
	compiler=$cc
	if [ -n "$win" ]; then
		toolchain; find_cc
		a=`"$compiler" -dumpmachine 2>/dev/null | sed 's/-.*//'`
		[ "$a" != i686 ] || a=i386
		d=`command -v "$compiler" 2>/dev/null || :`; d=`dirname "$d"`
		[ ! -f "$d/libclang_rt.asan_dynamic-$a.dll" ] || asan_dll="$d/libclang_rt.asan_dynamic-$a.dll"
		if [ -z "$asan_dll" ]; then
			echo "ASAN=1: no libclang_rt.asan_dynamic-$a.dll beside $compiler - AddressSanitizer on Windows needs" >&2
			echo "        clang with compiler-rt, such as the bundled llvm-mingw toolchain" >&2
			exit 1
		fi
	fi
	put compiler asan_flags asan_dll ;;

drm)
	case "$sys" in
	Linux|OpenBSD) ;;
	*) echo "make drm: the DRM front end supports Linux (evdev) and OpenBSD (wscons) only; this is $sys." >&2
	   echo "  The mode setting is portable, the input is not - see src/drm_input.h." >&2
	   exit 1 ;;
	esac
	default_out build/slopcraft-drm
	compiler=$cc
	case "$sys" in
	OpenBSD)
		audio_obj=src/audio_sndio.o; audio_lib='-lsndio -lm -lpthread'
		os_flags='-I/usr/local/include -I/usr/X11R6/include -I/usr/X11R6/include/libdrm'
		os_libs='-L/usr/local/lib -L/usr/X11R6/lib' ;;
	*)
		audio_obj=src/audio_alsa.o; audio_lib='-lasound -lm -lpthread'
		os_flags="$posix -I/usr/include/libdrm"; os_libs= ;;
	esac
	audio_env ' -lm -lpthread'
	probe_cc=$compiler; probe_flags="$os_flags $os_libs"
	dl_lib=; [ "$sys" != Linux ] || dl_lib=-ldl
	put compiler out audio_obj audio_lib os_flags os_libs probe_cc probe_flags dep_cflags dep_ldflags dl_lib ;;

*)
	echo "tools/gen/frontend.sh: no front end called $target" >&2
	exit 1 ;;
esac
