#!/bin/sh
# fastprobe.sh CC_AND_FLAGS PKGCONFIG - the Makefile's probe for the two optional speed libraries, libdeflate and
# libspng (the "optimized third-party libraries" of docs/DESIGN.md), run by the REQUIRE fragment after the required
# libraries. It prints two shell assignments for the caller to eval:
#
#   fast_cflags   what to add to the compile: the -I a library needs and -DSC_HAVE_LIBDEFLATE / -DSC_HAVE_SPNG
#   fast_libs     what to add to the link; empty when neither was found, and the build is then the same game,
#                 only slower to load (src/compress.c and src/png.c fall back to zlib and libpng)
#
# Where they are looked for:
#
#   build/deps   first, and nothing else when it is there for this compiler: "make fastlibs" builds both there,
#                the way this probe expects - static, libspng against zlib-ng (-lz-ng), SPNG_STATIC as src/png.c
#                defines it on Windows. It is only used when build/deps/.host, the target triple
#                tools/deps/fastlibs.sh built it for (cc -dumpmachine), is this compiler's: a tree copied from
#                another system (Windows to OpenBSD) carries that system's archives, which the linker skips member
#                by member ("neither ET_REL nor LLVM bitcode") or links half of. "make fastlibs" rebuilds them here.
#                A compiler for another architecture than x86_64 has its own, build/deps/<its triple> (fastlibs.sh
#                builds there for it), which is looked at first when it exists.
#   the system   on Unix, when there is no build/deps for this compiler: the packages (libdeflate and libspng from
#                pkg_add, pkg or apt - libdeflate-dev, libspng-dev), through pkg-config's libdeflate and spng when
#                PKGCONFIG names one that knows them, and as plain -ldeflate and -lspng when not. Never on Windows,
#                where the only libraries the build trusts are the ones it built itself (tools/deps and build/deps:
#                a pkg-config there is MSYS2's, whose libraries are built against another C runtime).
#
# Each library is believed only when a two-line program calling a real entry point of it compiles and links with
# CC_AND_FLAGS (the compiler and the platform flags the client is built with), so an archive that is there but empty,
# built for another target or missing its zlib-ng half is left out here rather than failing the client's link.
#
# It is a file rather than more of the REQUIRE fragment because every front end's recipe expands that fragment, and
# the make bundled with the Windows toolchain truncates a recipe at 8 kB (see MODE in the Makefile). Messages go to
# stderr; stdout carries only the answer.
cc=$1
pc=$2

try_lib() {
	printf '#include <%s>\nint main(void){%s}\n' "$1" "$2" > build/.probe.c
	$cc $3 build/.probe.c -o build/.probe $4 >/dev/null 2>&1
}

# build/deps/<triple> is a cross compiler's (tools/deps/fastlibs.sh: an x86_64 one builds into build/deps itself),
# and either is taken only when its .host is this compiler's triple
deps_ok=
want=`${cc%% *} -dumpmachine 2>/dev/null`
d=build/deps
[ -z "$want" ] || [ ! -d "build/deps/$want/lib" ] || d=build/deps/$want
if [ -d $d/lib ]; then
	have=`cat $d/.host 2>/dev/null`
	if [ -n "$want" ] && [ "$have" = "$want" ]; then
		deps_ok=1
	else
		echo "make: build/deps was built for ${have:-an unrecorded target}, not ${want:-this compiler's} - not used;" \
			"\"make fastlibs\" rebuilds it here" >&2
	fi
fi
sys=
case `uname -s 2>/dev/null` in MINGW*|MSYS*|CYGWIN*|Windows_NT) ;; *) [ -n "$deps_ok" ] || sys=1 ;; esac

cflags=
deps=
libs=
for f in LIBDEFLATE SPNG; do
	case $f in
	LIBDEFLATE) h=libdeflate.h; m=libdeflate; l=-ldeflate; dl=-ldeflate
		b='libdeflate_free_decompressor(libdeflate_alloc_decompressor()); return 0;' ;;
	SPNG) h=spng.h; m=spng; l=-lspng; dl='-lspng -lz-ng'
		b='spng_ctx_free(spng_ctx_new(0)); return 0;' ;;
	esac
	if [ -n "$deps_ok" ]; then
		try_lib "$h" "$b" "-I$d/include -DSPNG_STATIC" "-L$d/lib $dl" &&
			{ deps="$deps $dl"; cflags="$cflags -DSC_HAVE_$f"; }
	elif [ -n "$sys" ]; then
		cf=
		if [ -n "$pc" ] && "$pc" --exists $m 2>/dev/null; then
			cf=`"$pc" --cflags $m 2>/dev/null`
			l=`"$pc" --libs $m 2>/dev/null`
		fi
		try_lib "$h" "$b" "$cf" "$l" && { libs="$libs $l"; cflags="$cflags $cf -DSC_HAVE_$f"; }
	fi
	rm -f build/.probe.c build/.probe build/.probe.exe
done
[ -z "$deps" ] || { cflags="$cflags -I$d/include"; libs="-L$d/lib$deps$libs"; }

echo "fast_cflags='$cflags'; fast_libs='`echo $libs`'"
