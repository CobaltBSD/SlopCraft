#!/bin/sh
# SlopCraft - build the system libraries the client needs, for Windows.
#
# zlib, libpng, libogg + libvorbis and LibreSSL's libcrypto are not optional any more: the client is built against
# them and the in-house DEFLATE, PNG, Vorbis and RSA code is gone. Every Unix ships all four, so there "make deps"
# is a mistake - install the packages instead (see the manual, docs/manual/ch/02-building.tex). Windows ships none of them, which is what this is
# for. It downloads the tarballs listed in manifest.txt, checks each one against the SHA-256 recorded there
# (and its GPG signature, when the project publishes one and gpg is installed), and builds them from source with
# the same compiler the client is built with - the bundled tools/llvm-mingw-*/bin/clang - so the result is a set
# of static libraries with exactly the toolchain's ABI. Nothing is vendored: the repository carries this script
# and manifest.txt, and not one byte of what they fetch.
#
# There is exactly one exception to "built from source here", and it is opt-in and named: "mesa" (below), which
# downloads DLLs somebody else compiled. It is not in the default list, nothing else depends on it, and the
# section further down says what its hashes do and do not prove.
#
# LuaJIT is the sixth, and the one that is optional: it is the runtime behind the Lua modding API (src/mods.c),
# and a build without it is a supported build that simply has no mod loader. It is built here anyway, because on
# Windows there is no package to install it from and a player who wants mods should not have to find one.
#
# What comes out, all under tools/deps:
#
#	include/	zlib.h zconf.h png.h pngconf.h pnglibconf.h ogg/ vorbis/ openssl/ tls.h lua.h luajit.h ...
#	lib/		libz.a libpng.a libogg.a libvorbis.a libvorbisfile.a libcrypto.a libssl.a libtls.a libluajit-5.1.a
#	src/		the tarballs, their signatures and the unpacked trees
#	build/		the cmake build trees, each with its configure.log and build.log
#	gnupg/		a keyring of this script's own, holding the three upstream signing keys and nothing else
#	mesa/		only when "mesa" was asked for: include/ lib/ bin/ - prebuilt, see below
#	<triple>/	include/ lib/ build/ for another target than x86_64, e.g. aarch64-w64-windows-gnu/ (below)
#
# ANOTHER ARCHITECTURE. CC names the compiler, as it does for the client - "make deps CC=aarch64-w64-mingw32-clang"
# builds every library for Windows on arm64 with the bundled toolchain's arm64 compiler. The x86_64 libraries live
# directly in include/ and lib/, where they always have; any other target's go to a directory named by the
# compiler's triple (cc -dumpmachine), which tools/gen/frontend.sh points that compiler's build at. src/ is shared:
# the tarballs are the same, and the three libraries built inside their own source tree (zlib, libpng, LuaJIT) are
# unpacked afresh under <triple>/build for another target, so no object file is ever shared between two. Nothing is
# run that the target cannot run here: libpng's pngtest and LuaJIT's self-check are skipped for a cross build, and
# LuaJIT's build-time generators (minilua, buildvm) are compiled for this machine with the plain clang.
#
# Static libraries on purpose: build/slopcraft.exe then carries this code inside it and imports nothing but the
# Windows system DLLs, so the executable runs on a machine with no zlib1.dll, no libpng16-16.dll and no MinGW
# runtime beside it. libtls.a falls out of the LibreSSL build and is installed with it, unused; the client links
# libcrypto (the RSA half of the login, src/net_crypto.c) and libssl (the https:// client, src/tls/net_tls.c).
#
# Usage, from the top of the tree:
#
#	make deps		what you normally want
#	sh tools/deps/fetch.sh	the same thing
#	sh tools/deps/fetch.sh zlib libpng		just those two
#	sh tools/deps/fetch.sh luajit			just the Lua runtime (the one optional dependency)
#	sh tools/deps/fetch.sh mesa			Mesa for Windows - NOT built here, see below
#	sh tools/deps/fetch.sh fastlibs			the optional speed libraries' sources, for "make fastlibs"
#	sh tools/deps/fetch.sh clean			remove everything this built, including the tarballs
#
# Re-running is cheap: a library whose .a is already installed at the version in manifest.txt is skipped, so this
# only ever builds what is missing or out of date. Bumping a version in manifest.txt is enough to rebuild that one.
#
# MESA IS THE ODD ONE OUT, AND IT IS NOT BUILT HERE.
#
# "mesa" is not in the default list and never runs unless it is asked for by name. Everything else in this file
# is source that is compiled here with the client's own compiler; mesa is a set of DLLs somebody else compiled.
# It buys two things on Windows, both of them optional:
#
#	* "make tty" can then draw through a real OpenGL - Mesa's llvmpipe, or whichever gallium driver Mesa
#	  picks - instead of src/gl_soft.c, this tree's own rasteriser. Mesa's Windows build does ship EGL, and
#	  surfaceless EGL with a desktop GL context works there exactly as it does on Linux; the Makefile probes
#	  for it and says which path it took.
#	* the ordinary windowed build can be run entirely on llvmpipe, with no GPU driver involved, by putting
#	  Mesa's opengl32.dll beside the executable. Useful for testing on a machine with no usable GPU.
#
# What it CANNOT do is pretend to be built from pinned source. The SHA-256s in manifest.txt say the downloaded
# bytes are the bytes mesa-dist-win published - nothing more. Read the long note in manifest.txt before using
# it, and if you do not want a third-party binary on the machine, simply do not run this step: nothing else
# here depends on it and every target builds and runs without it.
#
# Needs: curl, tar, sha256sum (or shasum/openssl), cmake and make on PATH, plus a compiler - the bundled
# llvm-mingw when it is unpacked in tools/, otherwise whatever clang or gcc is on PATH. gpg is optional.
# The mesa step needs none of the compiler half, but does need python3 (tools/deps/un7z.py reads the .7z that
# mesa-dist-win publishes, because Git Bash has no 7-Zip and Windows' own bsdtar cannot decode LZMA).
# Plain POSIX sh: no bashisms, no arrays, no [[ ]].

set -e

# --- where everything is -------------------------------------------------------------------------------------
# Resolved from this script's own location, so it does not matter what directory it is run from.

here=`CDPATH= cd -- "\`dirname -- "$0"\`" && pwd -P`
DEPS=$here
ROOT=`CDPATH= cd -- "$here/../.." && pwd -P`
SRC=$DEPS/src
BLD=$DEPS/build
INC=$DEPS/include
LIB=$DEPS/lib
KEYRING=$DEPS/gnupg
MANIFEST=$DEPS/manifest.txt

say() { echo "deps: $*" >&2; }
die() { echo "deps: $*" >&2; exit 1; }

MESA=$DEPS/mesa

if [ "$1" = clean ]; then
	# etc/ and share/ are LibreSSL's doing: its install target also lays down a CA bundle, two sample .cnf
	# files and its manual pages. Nothing here uses them - the client links libcrypto and libssl, reads no config -
	# but they are part of what this script created, so they go too.
	say "removing $SRC $BLD $INC $LIB $KEYRING $MESA $DEPS/etc $DEPS/share"
	rm -rf "$SRC" "$BLD" "$INC" "$LIB" "$KEYRING" "$MESA" "$DEPS/etc" "$DEPS/share" "$DEPS"/*-w64-*
	rm -f "$DEPS"/.built-*
	exit 0
fi

# Put Mesa's DLLs beside an executable. Windows looks for a DLL in the directory the .exe is in and then in
# system32 - never on PATH before system32 - so an executable that is to run on Mesa's opengl32.dll rather than
# the system's has to have it as a neighbour. This is what the Makefile's terminal front end calls when it links
# EGL, and what to run by hand before running a windowed build on llvmpipe. Nothing happens when Mesa has not
# been fetched, which is the case this has to stay quiet about: every target builds without it.
#
#	sh tools/deps/fetch.sh mesa-dlls build/mesa
if [ "$1" = mesa-dlls ]; then
	[ -n "$2" ] || die "mesa-dlls needs a directory"
	[ -d "$MESA/bin" ] || exit 0
	mkdir -p "$2"
	for f in "$MESA"/bin/*.dll; do
		[ -f "$f" ] || continue
		b=`basename "$f"`
		[ "$2/$b" -nt "$f" ] 2>/dev/null || cp -f "$f" "$2/$b"
	done
	exit 0
fi

# --- what was asked for --------------------------------------------------------------------------------------
# In dependency order when no names are given: libpng links against the zlib built here, libvorbis against the
# libogg built here. Mesa is deliberately not in that list - see the header comment.

want=$*
[ -n "$want" ] || want="zlib libpng libogg libvorbis libressl luajit"

need_cc=''
for name in $want; do
	case $name in mesa|fastlibs|libdeflate|zlib-ng|libspng) ;; *) need_cc=1 ;; esac
done

# --- the toolchain -------------------------------------------------------------------------------------------
# The same rule the Makefile's windows target uses: prefer the bundled llvm-mingw when it is unpacked in tools/,
# fall back to a clang or gcc already on PATH. Resolved with cd + pwd rather than $PWD, because a Windows path
# with a drive letter in a colon-separated PATH is two broken entries.
#
# None of it is needed to fetch Mesa, which compiles nothing, so "fetch.sh mesa" on a machine with no compiler
# and no cmake is a perfectly good thing to do and is not failed here.

want_cc=${CC:-}
CC=; AR=; RANLIB=
triple=; sub=
if [ -n "$need_cc" ]; then
	toolchain=`CDPATH= cd -- "$ROOT/tools/llvm-mingw-20260908-ucrt-x86_64/bin" 2>/dev/null && pwd -P` || toolchain=
	if [ -n "$toolchain" ]; then
		PATH="$toolchain:$PATH"
		export PATH
		say "compiler: bundled llvm-mingw at $toolchain"
	fi

	# CC from the environment ("make deps" passes the Makefile's), when it is there; the Makefile's default cc
	# falls back to clang and gcc like no CC at all, but a compiler named on purpose that is not there is an error
	# rather than a silent x86_64 build
	if [ -n "$want_cc" ] && command -v "$want_cc" >/dev/null 2>&1; then CC=$want_cc
	elif [ -n "$want_cc" ] && [ "$want_cc" != cc ]; then die "CC=$want_cc is not on PATH"
	fi
	if [ -z "$CC" ] && command -v clang >/dev/null 2>&1; then CC=clang; fi
	if [ -z "$CC" ] && command -v gcc >/dev/null 2>&1; then CC=gcc; fi
	[ -n "$CC" ] || die "no clang or gcc on PATH. Unpack the bundled toolchain into tools/ or install one."

	# llvm-mingw's ar and ranlib are llvm-ar and llvm-ranlib; a gcc toolchain has the plain names. Ask for the
	# first that exists rather than assuming, so this works with either.
	for a in llvm-ar ar; do if command -v $a >/dev/null 2>&1; then AR=$a; break; fi; done
	for r in llvm-ranlib ranlib; do if command -v $r >/dev/null 2>&1; then RANLIB=$r; break; fi; done
	[ -n "${AR:-}" ] || die "no ar on PATH"
	[ -n "${RANLIB:-}" ] || die "no ranlib on PATH"

	for t in curl tar cmake make; do
		command -v $t >/dev/null 2>&1 || die "$t is not on PATH, and is needed to build the dependencies"
	done

	# The target: x86_64 into tools/deps itself, anything else into tools/deps/<triple> (see the header)
	triple=`"$CC" -dumpmachine 2>/dev/null` || triple=
	case $triple in
	x86_64-*|'') ;;
	*)	sub=$triple
		INC=$DEPS/$sub/include; LIB=$DEPS/$sub/lib; BLD=$DEPS/$sub/build
		say "target: $triple, into tools/deps/$sub" ;;
	esac
	cpu=`echo "${triple:-x86_64}" | sed 's/-.*//'`
	# LuaJIT's generators run here, so for another target they are built with this machine's own compiler
	host_cc=$CC
	if [ -n "$sub" ]; then
		host_cc=
		for h in clang gcc; do command -v $h >/dev/null 2>&1 && { host_cc=$h; break; }; done
	fi
else
	command -v curl >/dev/null 2>&1 || die "curl is not on PATH, and is needed to download anything"
fi
OUTD=$DEPS${sub:+/$sub}

# sha256sum is the GNU/Git-Bash name; shasum and openssl are the fallbacks elsewhere.
sha256_of() {
	if command -v sha256sum >/dev/null 2>&1; then sha256sum "$1" | cut -d' ' -f1
	elif command -v shasum >/dev/null 2>&1; then shasum -a 256 "$1" | cut -d' ' -f1
	elif command -v sha256 >/dev/null 2>&1; then sha256 -q "$1"
	elif command -v openssl >/dev/null 2>&1; then openssl dgst -sha256 "$1" | sed 's/.*= *//'
	else die "no sha256sum, shasum, sha256 or openssl to hash downloads with"
	fi
}

mkdir -p "$SRC" "$BLD" "$INC" "$LIB"

# --- the manifest --------------------------------------------------------------------------------------------
# Field 1 of a record is the library name, or the word "sig" for a signature line. Comments and blank lines are
# skipped. Read with a plain while-read so nothing here needs awk beyond field splitting.

field() {   # field <name> <column>   -> that column of that library's record
	awk -v n="$1" -v c="$2" '$1==n && $1!="sig" { print $c; exit }' "$MANIFEST"
}
sigfield() {   # sigfield <name> <column>   -> that column of that library's "sig" line, if it has one
	awk -v n="$1" -v c="$2" '$1=="sig" && $2==n { print $c; exit }' "$MANIFEST"
}

# --- download and verify -------------------------------------------------------------------------------------

download() {   # download <url> <destination>
	if [ -s "$2" ]; then return 0; fi
	say "fetching $1"
	curl -fsSL --retry 3 --retry-delay 2 --max-time 1800 -o "$2.part" "$1" || die "download failed: $1"
	mv -f "$2.part" "$2"
}

check_gpg() {   # check_gpg <name> <tarball>
	want_fp=`sigfield "$1" 3`
	sig_url=`sigfield "$1" 4`
	if [ -z "$sig_url" ]; then
		say "$1: upstream publishes no signature; the SHA-256 in manifest.txt is all there is"
		return 0
	fi
	if ! command -v gpg >/dev/null 2>&1; then
		say "$1: no gpg on PATH, so only the SHA-256 was checked"
		return 0
	fi
	sig=$SRC/`basename "$sig_url"`
	download "$sig_url" "$sig"

	# The signing key is fetched by fingerprint from a public keyserver, into a keyring of this script's own
	# under tools/deps/gnupg - not into the caller's, which is theirs and not ours to add to. Two things make
	# this worth doing rather than telling the user to run gpg --recv-keys themselves. The fingerprint is pinned
	# in manifest.txt, and a lookup by full fingerprint returns that key or nothing, so there is nothing for an
	# attacker to substitute - and if they did, the comparison below would throw it out. And a keyserver is
	# operated by none of zlib.net, Xiph or OpenBSD, so unlike the published SHA-256 lists, this check does not
	# come from the host that served the tarball.
	#
	# Two of them are tried, because one is not enough in practice. keys.openpgp.org strips every user ID whose
	# address the owner has not confirmed to it, and gpg refuses to import a key with no user ID at all
	# ("new key but contains no user ID - skipped"), which is exactly what happens to LibreSSL's key there.
	# keyserver.ubuntu.com still serves the user IDs, so it goes first and keys.openpgp.org is the fallback.
	mkdir -p "$KEYRING"
	chmod 700 "$KEYRING" 2>/dev/null || true
	key=$KEYRING/$want_fp.asc
	if [ ! -s "$key" ]; then
		for ks in "https://keyserver.ubuntu.com/pks/lookup?op=get&options=mr&search=0x$want_fp" \
		          "https://keys.openpgp.org/vks/v1/by-fingerprint/$want_fp"; do
			say "$1: fetching the signing key $want_fp from `echo "$ks" | sed 's|https://\([^/]*\)/.*|\1|'`"
			if curl -fsSL --max-time 120 -o "$key.part" "$ks" &&
			   grep -q 'BEGIN PGP PUBLIC KEY' "$key.part" &&
			   GNUPGHOME=$KEYRING gpg --batch --quiet --import "$key.part" >/dev/null 2>&1; then
				mv -f "$key.part" "$key"
				break
			fi
			rm -f "$key.part"
		done
	else
		GNUPGHOME=$KEYRING gpg --batch --quiet --import "$key" >/dev/null 2>&1 || true
	fi

	# --status-fd tells us the key that actually made the signature, which is the only thing worth testing: a
	# "Good signature" from a key nobody pinned would mean nothing. VALIDSIG means the signature verified;
	# EXPKEYSIG additionally means the key has since expired, which is not the same as revoked.
	status=`GNUPGHOME=$KEYRING gpg --batch --status-fd 1 --verify "$sig" "$2" 2>/dev/null` || true
	case $status in
	*VALIDSIG*) ;;
	*) say "$1: WARNING - could not check the signature; the key $want_fp could not be fetched."
	   say "$1: the SHA-256 matched, so this is not a failure, but the stronger check did not happen."
	   say "$1: to do it by hand:  gpg --recv-keys $want_fp && gpg --verify $sig $2"
	   return 0 ;;
	esac
	got_fp=`echo "$status" | sed -n 's/.*VALIDSIG \([0-9A-F]*\) .*/\1/p' | head -1`
	[ "$got_fp" = "$want_fp" ] || die "$1: signed by $got_fp, but manifest.txt pins $want_fp - refusing to build it"
	case $status in
	*EXPKEYSIG*) say "$1: good signature from $want_fp (the key has since expired; the signature itself is valid)" ;;
	*) say "$1: good signature from $want_fp" ;;
	esac
}

obtain() {   # obtain <name>   -> sets $tarball and $tree, verified and unpacked
	name=$1
	version=`field "$name" 2`
	want=`field "$name" 3`
	url=`field "$name" 4`
	[ -n "$url" ] || die "$name is not in manifest.txt"
	tarball=$SRC/`basename "$url"`
	dir=`field "$name" 5`
	tree=$SRC/${dir:-$name-$version}

	download "$url" "$tarball"
	got=`sha256_of "$tarball"`
	if [ "$got" != "$want" ]; then
		rm -f "$tarball"
		die "$name: SHA-256 mismatch - manifest.txt says $want, the download hashed to $got. The file has been
      deleted. Either the download was tampered with, or manifest.txt is out of date; do not build it either way."
	fi
	say "$name $version: sha256 ok"
	check_gpg "$name" "$tarball"

	[ -d "$tree" ] || { say "$name: unpacking"; ( cd "$SRC" && tar xzf "$tarball" ); }
	[ -d "$tree" ] || die "$name: $tarball did not unpack to $tree"
	if [ -n "$sub" ]; then
		# another target builds in a fresh tree of its own, never in one an x86_64 build left objects in
		tree=$BLD/${dir:-$name-$version}
		rm -rf "$tree"; ( cd "$BLD" && tar xzf "$tarball" )
		[ -d "$tree" ] || die "$name: $tarball did not unpack to $tree"
	fi
}

# The optional speed libraries (manifest.txt, "THE OPTIONAL SPEED LIBRARIES"): fetched, verified and unpacked
# exactly as obtain does, but into tools/deps/src/<directory>/ as tools/deps/fastlibs.sh expects them, and not
# built here - "make fastlibs" builds them, into build/deps. Nothing to sign, so no check_gpg.
obtain_fast() {   # obtain_fast <name>
	version=`field "$1" 2`
	want=`field "$1" 3`
	url=`field "$1" 4`
	ftree=`field "$1" 5`
	fdir=`field "$1" 6`
	[ -n "$fdir" ] || die "$1 is not in manifest.txt"
	mkdir -p "$SRC/$fdir"
	tarball=$SRC/$fdir/$ftree.tar.gz
	download "$url" "$tarball"
	got=`sha256_of "$tarball"`
	if [ "$got" != "$want" ]; then
		rm -f "$tarball"
		die "$1: SHA-256 mismatch - manifest.txt says $want, the download hashed to $got. The file has been
      deleted. Either the download was tampered with, or manifest.txt is out of date; do not build it either way."
	fi
	say "$1 $version: sha256 ok (no upstream signature or checksum list exists; see manifest.txt)"
	[ -d "$SRC/$fdir/$ftree" ] || { say "$1: unpacking"; ( cd "$SRC/$fdir" && tar xzf "$ftree.tar.gz" ); }
	[ -d "$SRC/$fdir/$ftree" ] || die "$1: $tarball did not unpack to $SRC/$fdir/$ftree"
}

# A library is up to date when its .a exists and the stamp beside it names the version in the manifest. The stamp
# is what makes a version bump rebuild: nothing else in tools/deps records which version the .a came from.
uptodate() {   # uptodate <name> <library file>
	[ -f "$LIB/$2" ] || return 1
	[ "`cat "$OUTD/.built-$1" 2>/dev/null`" = "`field "$1" 2`" ] || return 1
	say "$1 `field "$1" 2`: already built, skipping"
	return 0
}
stamp() { echo "`field "$1" 2`" > "$OUTD/.built-$1"; }

# --- cmake, the way all three cmake builds want it -----------------------------------------------------------
# A native Windows build, but announced as a cross build (CMAKE_SYSTEM_NAME plus an explicit processor), because
# that is the only way to stop cmake looking for MSVC when it is run from a POSIX shell. The processor has to be
# spelled out: naming the system makes cmake treat this as a cross compile, and it then leaves
# CMAKE_SYSTEM_PROCESSOR empty, which LibreSSL uses to pick crypto/arch/<arch>.
#
# -ffile-prefix-map: a library that reports errors by __FILE__ (LibreSSL does, in every file) would otherwise
# carry the absolute path of this checkout - and with it the builder's user name - into every client linked
# against it. The source tree is mapped to its own name, in both spellings a Windows path has here.
cmake_configure() {   # cmake_configure <build dir> <source dir> [extra args...]
	b=$1; s=$2; shift 2
	mkdir -p "$b"
	sn=`basename "$s"`
	sw=`cd "$s" && { pwd -W 2>/dev/null || pwd; }`
	sp=`cd "$s" && pwd`
	( cd "$b" && cmake -G "Unix Makefiles" \
		-DCMAKE_C_FLAGS="-ffile-prefix-map=$sw=$sn -ffile-prefix-map=$sp=$sn" \
		-DCMAKE_SYSTEM_NAME=Windows -DCMAKE_SYSTEM_PROCESSOR="$cpu" \
		-DCMAKE_C_COMPILER="$CC" -DCMAKE_AR="`command -v $AR`" -DCMAKE_RANLIB="`command -v $RANLIB`" \
		-DCMAKE_MAKE_PROGRAM=make -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF \
		-DCMAKE_PREFIX_PATH="$OUTD" -DCMAKE_INSTALL_PREFIX="$OUTD" \
		"$@" "$s" >"$b/configure.log" 2>&1 ) || {
			tail -30 "$b/configure.log" >&2
			die "cmake failed in $b (full log: $b/configure.log)"
		}
}
cmake_build() {   # cmake_build <build dir>
	( cd "$1" && make -j"$jobs" >"$1/build.log" 2>&1 && make install >>"$1/build.log" 2>&1 ) || {
		tail -30 "$1/build.log" >&2
		die "build failed in $1 (full log: $1/build.log)"
	}
}

jobs=`getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4`
[ "$jobs" -gt 0 ] 2>/dev/null || jobs=4

# --- the five builds -----------------------------------------------------------------------------------------

build_zlib() {
	uptodate zlib libz.a && return 0
	obtain zlib
	# Not cmake: zlib ships win32/Makefile.gcc, which is the mingw build its own maintainers support and which
	# produces the static libz.a and nothing else. Installing is three copies, so it is done here rather than
	# through that makefile's install target, which also wants to place the DLL.
	say "zlib: building"
	( cd "$tree" && make -f win32/Makefile.gcc -j"$jobs" libz.a \
		CC="$CC" AR="$AR" RC=llvm-windres STRIP=llvm-strip LOC="-O2 -DNDEBUG" ) >"$tree/build.log" 2>&1 || {
			tail -20 "$tree/build.log" >&2; die "zlib build failed (log: $tree/build.log)"; }
	cp -f "$tree/libz.a" "$LIB/"
	cp -f "$tree/zlib.h" "$tree/zconf.h" "$INC/"
	stamp zlib
	say "zlib: installed libz.a"
}

build_libpng() {
	uptodate libpng libpng.a && return 0
	obtain libpng
	# scripts/makefile.gcc is libpng's own generic static-library makefile: it copies the prebuilt pnglibconf.h
	# and needs to be pointed at a zlib, which is the one built just above - so libpng.a is bound to our libz.a
	# rather than to whatever else might be on the system. pngtest is built and run as a self-check.
	say "libpng: building"
	( cd "$tree" && make -f scripts/makefile.gcc -j"$jobs" libpng.a pngtest.exe \
		CC="$CC" LD="$CC" AR="$AR" RANLIB="$RANLIB" EXEEXT=.exe \
		ZLIBINC="$INC" ZLIBLIB="$LIB" ) >"$tree/build.log" 2>&1 || {
			tail -20 "$tree/build.log" >&2; die "libpng build failed (log: $tree/build.log)"; }
	if [ -n "$sub" ]; then
		say "libpng: pngtest is built for $triple, which cannot run here - not run"
	else
		( cd "$tree" && ./pngtest.exe ) >"$tree/pngtest.log" 2>&1 || {
			tail -20 "$tree/pngtest.log" >&2; die "libpng built but its own pngtest failed"; }
		say "libpng: pngtest passed"
	fi
	cp -f "$tree/libpng.a" "$LIB/"
	cp -f "$tree/png.h" "$tree/pngconf.h" "$tree/pnglibconf.h" "$INC/"
	stamp libpng
	say "libpng: installed libpng.a"
}

build_libogg() {
	uptodate libogg libogg.a && return 0
	obtain libogg
	say "libogg: building"
	cmake_configure "$BLD/ogg" "$tree" -DINSTALL_DOCS=OFF
	cmake_build "$BLD/ogg"
	stamp libogg
	say "libogg: installed libogg.a"
}

build_libvorbis() {
	uptodate libvorbis libvorbisfile.a && return 0
	obtain libvorbis
	# libvorbis 1.3.7 still says cmake_minimum_required(VERSION 2.8.12), which cmake 4 refuses outright; the
	# policy floor below is cmake's own documented way to build such a tree without editing it. CMAKE_PREFIX_PATH
	# (set in cmake_configure) is how its find_package(Ogg) lands on the libogg built above.
	say "libvorbis: building"
	cmake_configure "$BLD/vorbis" "$tree" -DCMAKE_POLICY_VERSION_MINIMUM=3.5
	cmake_build "$BLD/vorbis"
	stamp libvorbis
	say "libvorbis: installed libvorbis.a and libvorbisfile.a"
}

build_libressl() {
	uptodate libressl libcrypto.a && return 0
	obtain libressl
	# The slow one - a few minutes. Only libcrypto is linked into the client (the RSA half of the login
	# handshake); libssl and libtls come along because LibreSSL's install target ships all three.
	#
	# -DHAVE_ENDIAN_H:INTERNAL=0 is not a preference, it is a workaround, and it has to be on the command line
	# rather than in the tree: clang ships an <endian.h> of its own in its resource directory, so LibreSSL's
	# check_include_files(endian.h) succeeds and it stops using its Windows compat header - but clang's header
	# defines only the byte-order macros, not be32toh/htobe32/le32toh, and every file that includes
	# crypto_internal.h then fails to compile. Pre-seeding the cache variable makes check_include_files skip the
	# probe (it only runs when the variable is undefined), so the compat header is used, which is correct here.
	say "libressl: building (this one takes a few minutes)"
	cmake_configure "$BLD/libressl" "$tree" \
		-DLIBRESSL_APPS=OFF -DLIBRESSL_TESTS=OFF -DHAVE_ENDIAN_H:INTERNAL=0
	cmake_build "$BLD/libressl"
	stamp libressl
	say "libressl: installed libcrypto.a"
}

build_luajit() {
	uptodate luajit libluajit-5.1.a && return 0
	obtain luajit
	# Not cmake: LuaJIT ships its own hand-written makefile and explicitly does not support any other build
	# system. BUILDMODE=static drops the lua51.dll half, so what comes out is one libluajit.a and nothing that
	# needs a DLL beside the client. HOST_CC is the same compiler in an x86_64 build: LuaJIT first builds minilua
	# and buildvm for the host, runs them to generate the VM and the bytecode headers, and only then compiles the
	# library - so a mismatched host compiler is the usual way this fails. For another target (arm64) HOST_CC is
	# this machine's plain clang, which is what LuaJIT's cross build wants: a 64-bit host for a 64-bit target.
	#
	# The install target is Unix-only (it wants symlinks and a share/luajit-2.1/jit tree), so the three files
	# that matter are copied by hand, the same way zlib's are. The jit/*.lua modules are deliberately not
	# installed: they are needed only by luajit -jdump / -jp, which nothing here runs, and the JIT compiler
	# itself is entirely inside the library.
	#
	# BRANCH TRACKING. LuaJIT's interpreter is hand-written assembly with a threaded dispatch and its JIT emits
	# machine code at run time, so on a system that enforces hardware branch-target control-flow integrity -
	# OpenBSD 7.4 and later do, IBT on amd64 and BTI on arm64 - every one of those indirect branches has to land
	# on an endbr64 or a bti instruction or the process takes a SIGILL. LuaJIT grew the landing pads upstream in
	# 2025, but they are off by default because they cost interpreter speed on every x64 CPU whether the feature
	# is enforced or not: src/lj_arch.h turns them on only when LUAJIT_ENABLE_CET_BR is defined AND the compiler
	# is already generating branch-protected code (__CET__ & 1, or __ARM_FEATURE_BTI_DEFAULT & 1).
	#
	# So ask the compiler rather than the system: if it defines either macro by itself - which is what a
	# toolchain configured to build everything else with branch protection does, and what OpenBSD's clang does
	# on amd64 and arm64 - then build LuaJIT to match. Otherwise leave it alone and pay nothing. This is the
	# same decision OpenBSD's lang/luajit port makes (XCFLAGS=-DLUAJIT_ENABLE_CET_BR on amd64 and aarch64),
	# which is how it was able to stop marking its consumers USE_NOBTCFI.
	cet=''
	if printf '#if !((__CET__ & 1) || (__ARM_FEATURE_BTI_DEFAULT & 1))\n#error no\n#endif\nint main(void){return 0;}\n' \
		> "$BLD/.cet.c" 2>/dev/null && "$CC" -fsyntax-only "$BLD/.cet.c" >/dev/null 2>&1; then
		cet=' -DLUAJIT_ENABLE_CET_BR'
		say "luajit: the compiler generates branch-protected code - building with -DLUAJIT_ENABLE_CET_BR"
	fi
	rm -f "$BLD/.cet.c"
	say "luajit: building"
	( cd "$tree" && make -j"$jobs" CC="$CC" HOST_CC="$host_cc" TARGET_SYS=Windows BUILDMODE=static \
		XCFLAGS="$cet" CFLAGS="-O2 -fno-strict-aliasing" ) >"$tree/build.log" 2>&1 || {
			tail -20 "$tree/build.log" >&2; die "luajit build failed (log: $tree/build.log)"; }
	[ -f "$tree/src/libluajit.a" ] || die "luajit: built, but src/libluajit.a is not there"
	# Named libluajit-5.1.a, which is what LuaJIT installs itself on every other system and therefore what
	# -lluajit-5.1 finds; the Makefile's probe tries that spelling first.
	cp -f "$tree/src/libluajit.a" "$LIB/libluajit-5.1.a"
	"$RANLIB" "$LIB/libluajit-5.1.a"
	for h in lua.h luaconf.h lualib.h lauxlib.h luajit.h; do
		cp -f "$tree/src/$h" "$INC/"
	done
	# A self-check, since this one has a code generator in the middle of its build: run the interpreter it also
	# produced and make it report that the JIT is on. A LuaJIT whose VM did not assemble correctly fails here
	# rather than inside the client.
	if [ -z "$sub" ] && [ -x "$tree/src/luajit.exe" ]; then
		v=`"$tree/src/luajit.exe" -e 'io.write(jit.version, " jit=", tostring(jit.status()))' 2>&1` ||
			die "luajit: built, but the interpreter it produced does not run: $v"
		say "luajit: self-check: $v"
	fi
	stamp luajit
	say "luajit: installed libluajit-5.1.a"
}

# --- mesa: the one thing here that is a binary somebody else built ---------------------------------------------
# Two archives from the same mesa-dist-win release, both pinned by SHA-256 in manifest.txt like everything else:
#
#	mesa3d-<v>-devel-mingw.7z	the EGL headers and the mingw import libraries (libEGL.dll.a,
#					opengl32.dll.a) - what the terminal front end compiles and links against
#	mesa3d-<v>-release-mingw.7z	the DLLs themselves, of which four are installed: opengl32.dll and
#					libEGL.dll (both thin - the entry points and nothing else),
#					libgallium_wgl.dll (the whole of Mesa, llvmpipe and LLVM inside it) and
#					dxil.dll (only the d3d12 driver uses it; small, and it saves a confusing
#					failure on a machine where Mesa picks that driver)
#
# Why opengl32.dll is installed alongside libEGL.dll even though this is the EGL path: on Windows those two are
# separate front doors onto the SAME libgallium_wgl.dll, and the GL entry points a program links (glClear,
# glReadPixels, ...) come from opengl32.dll. With Mesa's opengl32.dll beside the executable they are dispatched
# to the context EGL made; with the system's, they are Microsoft's GDI OpenGL, which knows nothing about that
# context and quietly answers NULL to glGetString. Both DLLs, or neither.
#
# The GL headers are deliberately NOT installed. <GL/gl.h> keeps coming from the toolchain, the same header the
# ordinary windowed build compiles against, so linking EGL changes which driver draws and nothing else.
install_mesa() {
	version=`field mesa 2`
	[ -n "$version" ] || die "mesa is not in manifest.txt"
	if [ -f "$MESA/bin/opengl32.dll" ] && [ "`cat "$DEPS/.built-mesa" 2>/dev/null`" = "$version" ]; then
		say "mesa $version: already installed, skipping"
		return 0
	fi

	python=''
	for p in python3 python py; do
		if command -v $p >/dev/null 2>&1 && $p -c 'import lzma' >/dev/null 2>&1; then python=$p; break; fi
	done
	[ -n "$python" ] || die "mesa: no python3 with the lzma module on PATH, and tools/deps/un7z.py needs one
      to read the .7z archives mesa-dist-win publishes. Install Python 3, or unpack the two archives by hand
      into tools/deps/mesa (see the layout in this script)."

	say "mesa $version: this is a BINARY DISTRIBUTION - nothing below is compiled here."
	say "mesa $version: the SHA-256s prove only that these are the bytes mesa-dist-win published."

	for part in devel release; do
		url=`field "mesa-$part" 4`
		wanthash=`field "mesa-$part" 3`
		[ -n "$url" ] || die "mesa-$part is not in manifest.txt"
		arc=$SRC/`basename "$url"`
		download "$url" "$arc"
		got=`sha256_of "$arc"`
		if [ "$got" != "$wanthash" ]; then
			rm -f "$arc"
			die "mesa-$part: SHA-256 mismatch - manifest.txt says $wanthash, the download hashed to $got.
      The file has been deleted. Either the download was tampered with, or manifest.txt is out of date; do not
      unpack it either way."
		fi
		say "mesa-$part $version: sha256 ok"
	done

	rm -rf "$MESA"
	mkdir -p "$MESA"
	# The release archive is one solid ~530MB block, so this takes a minute or so however few files are asked
	# for; un7z.py checks every one against the CRC32 the archive carries for it.
	say "mesa: unpacking the import libraries and headers"
	$python "$DEPS/un7z.py" x "$SRC/mesa3d-$version-devel-mingw.7z" "$MESA/d" \
		include/EGL include/KHR lib/x64 >&2 || die "mesa: unpacking the devel archive failed"
	say "mesa: unpacking the DLLs (a minute or so; the archive is one solid block)"
	$python "$DEPS/un7z.py" x "$SRC/mesa3d-$version-release-mingw.7z" "$MESA/r" \
		x64/opengl32.dll x64/libEGL.dll x64/libgallium_wgl.dll x64/dxil.dll >&2 ||
		die "mesa: unpacking the release archive failed"

	mkdir -p "$MESA/include" "$MESA/lib" "$MESA/bin"
	cp -R "$MESA/d/include/EGL" "$MESA/d/include/KHR" "$MESA/include/"
	cp -f "$MESA/d/lib/x64/libEGL.dll.a" "$MESA/d/lib/x64/opengl32.dll.a" "$MESA/lib/"
	cp -f "$MESA/r/x64/opengl32.dll" "$MESA/r/x64/libEGL.dll" \
	      "$MESA/r/x64/libgallium_wgl.dll" "$MESA/r/x64/dxil.dll" "$MESA/bin/"
	rm -rf "$MESA/d" "$MESA/r"

	stamp mesa
	say "mesa $version: installed"
	say "  tools/deps/mesa/include   EGL/ and KHR/ headers"
	say "  tools/deps/mesa/lib       libEGL.dll.a, opengl32.dll.a (mingw import libraries)"
	say "  tools/deps/mesa/bin       the four DLLs; they have to sit beside the .exe that uses them"
	say "mesa: \"make tty\" will now find EGL and say so. For a windowed build on llvmpipe:"
	say "  make windows EXE=build/mesa/slopcraft.exe && sh tools/deps/fetch.sh mesa-dlls build/mesa"
	say "  then GALLIUM_DRIVER=llvmpipe build/mesa/slopcraft.exe   (without it Mesa picks its best driver)"
}

# --- go ------------------------------------------------------------------------------------------------------

for name in $want; do
	case $name in
	zlib)      build_zlib ;;
	libpng)    build_libpng ;;
	libogg)    build_libogg ;;
	libvorbis) build_libvorbis ;;
	libressl|openssl) build_libressl ;;
	luajit)    build_luajit ;;
	mesa)      install_mesa ;;
	fastlibs)  for f in zlib-ng libdeflate libspng; do obtain_fast $f; done ;;
	libdeflate|zlib-ng|libspng) obtain_fast "$name" ;;
	*) die "unknown library \"$name\"; known: zlib libpng libogg libvorbis libressl luajit mesa fastlibs" ;;
	esac
done

if [ -z "$need_cc" ]; then
	case " $want " in
	*" mesa "*) say "done. Mesa is in tools/deps/mesa; nothing else here was touched." ;;
	*) say "done. The sources are in tools/deps/src/dl_*; \"make fastlibs\" builds them into build/deps." ;;
	esac
	exit 0
fi

say "done. Headers in tools/deps${sub:+/$sub}/include, static libraries in tools/deps${sub:+/$sub}/lib:"
ls "$LIB" | sed 's/^/deps:   /' >&2
