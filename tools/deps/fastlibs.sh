#!/bin/sh
# fastlibs.sh - build the optional speed libraries into build/deps/{include,lib}.
#
#	sh tools/deps/fastlibs.sh		all three (what "make fastlibs" runs)
#	sh tools/deps/fastlibs.sh libdeflate spng	just those
#	sh tools/deps/fastlibs.sh clean		remove build/deps
#
# These are the "optimized third-party libraries" of docs/DESIGN.md, and none of them is required: the Makefile's
# REQUIRE fragment probes for each and builds without it when it is absent, which is what a Unix build without the
# packages gets (docs/manual/ch/02-building.tex).
#
#	libdeflate 1.22		src/compress.c   every inflate: region chunks, NBT .dat files, packets, zip entries
#	zlib-ng 2.2.2		src/compress.c   the network's deflate; and the inflate inside libspng (below)
#	libspng 0.7.4		src/png.c        PNG decoding (libpng stays for encoding, and as the fallback decoder)
#
# mimalloc 2.1.7 was measured as the process allocator beside these and did not pay: more memory, no less CPU
# (docs/manual ch. 16, "Libraries"). It is neither fetched nor built.
#
# The sources are NOT fetched here: they are expected unpacked under tools/deps/src/dl_<name>/, which is where
# "sh tools/deps/fetch.sh fastlibs" downloads, verifies (the SHA-256s pinned in tools/deps/manifest.txt) and
# unpacks them. Each is configured with its own CMake and built with ninja, static, with the client's compiler -
# nothing of theirs is run but their build. Samurai (samu), the ninja-compatible tool the BSDs and Alpine package
# (OpenBSD: devel/samurai), does just as well: the first of ninja and samu on PATH is used, or the one $NINJA names
# (a name on PATH or a path; "make fastlibs NINJA=..." passes it), and is handed to CMake as CMAKE_MAKE_PROGRAM with
# -G Ninja, since a CMake before 3.17 does not look for samu itself. The compiler is $CC, which "make fastlibs"
# passes as the Makefile's CC; run by hand it defaults to cc, and where there is no cc (Windows without the bundled
# toolchain's cc.exe) to clang and then gcc, the same fallback the Makefile's windows target uses.
# Output goes to build/deps of the tree this is run from, never into tools/deps, so a checkout's libraries are its
# own: build/deps/build/<name> holds each build tree with its configure.log and build.log. That is for an x86_64
# compiler; one for another architecture - "make fastlibs CC=aarch64-w64-mingw32-clang", Windows on arm64 - builds
# into build/deps/<triple> (its cc -dumpmachine) instead, laid out the same way, so the x86_64 libraries and the
# cross compiler's live side by side and tools/gen/fastprobe.sh finds each compiler's own.
#
# zlib-ng is built in its native API (zng_* names, <zlib-ng.h>, libz-ng.a), not its zlib-compat mode, so it sits
# beside the stock zlib in tools/deps rather than replacing it: saves must keep being written by stock zlib, whose
# level-6 output is java.util.zip's byte for byte (tests/test_deflate.c), and zlib-ng's deflate is a different
# (valid) stream. libspng is built against zlib-ng through build/deps/zshim/zlib.h, which maps the dozen zlib
# names spng.c uses onto zlib-ng's; it is spng's only dependency.
set -e

# cmake on Windows is a native program and wants C:/... paths, which the shell's own tools accept too.
here=`pwd -W 2>/dev/null || pwd`
SRC=tools/deps/src
OUT=$here/build/deps

say() { echo "fastlibs: $*" >&2; }
die() { echo "fastlibs: $*" >&2; exit 1; }

if [ "$1" = clean ]; then rm -rf "$OUT"; say "removed build/deps"; exit 0; fi

# The bundled toolchain first on PATH, as the Makefile's windows target does.
tc=`cd tools/llvm-mingw-*-ucrt-x86_64/bin 2>/dev/null && pwd -P || :`
[ -z "$tc" ] || { PATH="$tc:$PATH"; export PATH; }
CC=${CC:-cc}
command -v "$CC" >/dev/null 2>&1 || { command -v clang >/dev/null 2>&1 && CC=clang; } || \
	{ command -v gcc >/dev/null 2>&1 && CC=gcc; } || die "no $CC, clang or gcc on PATH"
command -v cmake >/dev/null 2>&1 || die "no cmake on PATH"
# The ninja: $NINJA, else ninja, else samu
if [ -n "${NINJA:-}" ]; then
	nj=`command -v "$NINJA" 2>/dev/null` || die "NINJA=$NINJA: no such program"
else
	nj=`command -v ninja 2>/dev/null || command -v samu 2>/dev/null` ||
		die "no ninja or samu (samurai) on PATH - install either one (OpenBSD: pkg_add ninja, or pkg_add samurai), or name it with NINJA="
fi
"$nj" --version >/dev/null 2>&1 || die "$nj --version does not run: is it a ninja?"
# CMake is a native program on Windows, so its path is given as C:/..., with the .exe a shell leaves off
d=`dirname "$nj"`; d=`cd "$d" && { pwd -W 2>/dev/null || pwd; }`; nj=$d/`basename "$nj"`
case "$nj" in *.exe) ;; *) [ ! -f "$nj.exe" ] || nj=$nj.exe ;; esac
say "build tool: $nj (`"$nj" --version 2>/dev/null`)"
AR=`command -v llvm-ar || command -v ar`
RANLIB=`command -v llvm-ranlib || command -v ranlib`

# build/deps itself belongs to one x86_64 target: the triple the compiler builds for, kept in build/deps/.host (and
# in build/deps/<triple>/.host for the others), which the Makefile's probe compares with its own compiler's before it
# uses anything here. A tree copied from another system
# (the Windows checkout copied to OpenBSD) brings that system's archives and CMake trees; they are removed and every
# library is built again, since one left behind - libz-ng.a, which spng's build reuses when it is there - would be
# linked as a foreign archive ("archive member ... is neither ET_REL nor LLVM bitcode").
host=`"$CC" -dumpmachine 2>/dev/null` || host=''
[ -n "$host" ] || die "$CC -dumpmachine says nothing: cannot tell which target build/deps is for"
cpu=`echo "$host" | sed 's/-.*//'`
case $cpu in
x86_64|amd64)
	# the x86_64 libraries: build/deps itself, cleared (but for the other targets' directories) when it is another
	# system's
	if [ -d "$OUT/lib" ] && [ "`cat "$OUT/.host" 2>/dev/null`" != "$host" ]; then
		say "build/deps was built for `cat "$OUT/.host" 2>/dev/null || echo 'an unrecorded target'`, not $host: removing it and building every library again"
		rm -rf "$OUT/include" "$OUT/lib" "$OUT/build" "$OUT/zshim" "$OUT/.host"
		set -- zlib-ng libdeflate spng
	fi ;;
*)	OUT=$OUT/$host
	say "target: $host, into build/deps/$host" ;;
esac
INC=$OUT/include
LIB=$OUT/lib
BLD=$OUT/build

case `uname -s` in
  MINGW*|MSYS*|CYGWIN*|Windows_NT) sysargs="-DCMAKE_SYSTEM_NAME=Windows -DCMAKE_SYSTEM_PROCESSOR=$cpu" ;;
  *) sysargs='' ;;
esac

mkdir -p "$INC" "$LIB" "$BLD"
echo "$host" > "$OUT/.host"

# cmake_build <name> <source dir> [extra cmake args...]: configure, build and install one library into build/deps
cmake_build() {
	n=$1; s=$2; shift 2
	[ -d "$s" ] || die "$n: no source at $s - run \"sh tools/deps/fetch.sh fastlibs\" first"
	b=$BLD/$n
	rm -rf "$b"; mkdir -p "$b"
	say "$n: configuring"
	cmake -S "$s" -B "$b" -G Ninja -DCMAKE_MAKE_PROGRAM="$nj" $sysargs \
		-DCMAKE_C_COMPILER="$CC" -DCMAKE_AR="$AR" -DCMAKE_RANLIB="$RANLIB" \
		-DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF -DCMAKE_INSTALL_PREFIX="$OUT" \
		-DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_INSTALL_INCLUDEDIR=include \
		"$@" >"$b/configure.log" 2>&1 || { tail -30 "$b/configure.log" >&2; die "$n: cmake failed ($b/configure.log)"; }
	say "$n: building"
	{ cmake --build "$b" && cmake --install "$b"; } >"$b/build.log" 2>&1 ||
		{ tail -30 "$b/build.log" >&2; die "$n: build failed ($b/build.log)"; }
}

build_zlibng() {
	cmake_build zlib-ng "$SRC/dl_zlibng/zlib-ng-2.2.2" -DZLIB_COMPAT=OFF -DZLIB_ENABLE_TESTS=OFF \
		-DZLIBNG_ENABLE_TESTS=OFF -DWITH_GTEST=OFF -DWITH_GZFILEOP=OFF -DWITH_NATIVE_INSTRUCTIONS=OFF \
		-DWITH_RUNTIME_CPU_DETECTION=ON
	# Its static library is libz-ng.a on mingw and on Unix alike; a stray import library would win over it.
	rm -f "$LIB/libz-ng.dll.a"
	say "zlib-ng: installed libz-ng.a"
}

build_libdeflate() {
	cmake_build libdeflate "$SRC/dl_libdeflate/libdeflate-1.22" -DLIBDEFLATE_BUILD_SHARED_LIB=OFF \
		-DLIBDEFLATE_BUILD_STATIC_LIB=ON -DLIBDEFLATE_BUILD_GZIP=OFF -DLIBDEFLATE_BUILD_TESTS=OFF
	say "libdeflate: installed libdeflate.a"
}

build_spng() {
	[ -f "$LIB/libz-ng.a" ] || build_zlibng
	# The shim: spng.c includes <zlib.h> and calls inflateInit2/inflate/inflateValidate/inflateEnd, crc32, and the
	# deflate and compress calls of its encoder (unused here); zlib-ng's native API has every one of them as zng_<name>.
	z=$OUT/zshim
	mkdir -p "$z"
	cat > "$z/zlib.h" <<'EOF'
/* zlib.h for building libspng against zlib-ng's native API (tools/deps/fastlibs.sh). */
#ifndef SC_ZSHIM_H
#define SC_ZSHIM_H
#include <zlib-ng.h>
#define uLongf size_t      /* zconf-ng.h has uInt, uLong and Bytef; compress2's length is a size_t here */
#define ZLIB_VERNUM 0x12b0
#define z_stream zng_stream
#define inflateInit2 zng_inflateInit2
#define inflateValidate zng_inflateValidate
#define inflate zng_inflate
#define inflateEnd zng_inflateEnd
#define deflateInit2 zng_deflateInit2
#define deflateBound zng_deflateBound
#define deflate zng_deflate
#define deflateEnd zng_deflateEnd
#define crc32 zng_crc32
#define compressBound zng_compressBound
#define compress2 zng_compress2
#endif
EOF
	cmake_build spng "$SRC/dl_spng/libspng-0.7.4" -DSPNG_SHARED=OFF -DSPNG_STATIC=ON -DBUILD_EXAMPLES=OFF \
		-DZLIB_INCLUDE_DIR="$z;$INC" -DZLIB_LIBRARY="$LIB/libz-ng.a" -DCMAKE_C_FLAGS="-I$INC"
	# The static library is libspng_static.a; give it the name the probe links (-lspng).
	[ -f "$LIB/libspng_static.a" ] && cp -f "$LIB/libspng_static.a" "$LIB/libspng.a"
	[ -f "$LIB/libspng.a" ] || die "spng: no static library was installed"
	rm -f "$LIB/libspng.dll.a"
	say "spng: installed libspng.a"
}

want="$*"
[ -n "$want" ] || want="zlib-ng libdeflate spng"
for w in $want; do
	case $w in
	  zlib-ng|zlibng) build_zlibng ;;
	  libdeflate)     build_libdeflate ;;
	  spng|libspng)   build_spng ;;
	  *) die "unknown library $w (zlib-ng libdeflate spng)" ;;
	esac
done
say "done: $OUT/include and $OUT/lib"
