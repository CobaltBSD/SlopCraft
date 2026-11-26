#!/bin/sh
# archcheck.sh - compiles the tree for arm64 and riscv64 on the x86_64 Windows build machine, which can run neither.
# Run from the project root (Git Bash); it builds nothing anyone uses and writes only under build/archcheck/.
#
#   sh tools/unixcheck/archcheck.sh          all of it (several minutes: the first part is a whole build's worth)
#   sh tools/unixcheck/archcheck.sh quick    the second part only
#
# 1. aarch64-w64-mingw32 (Windows on arm64), with the bundled llvm-mingw's own headers and libraries: every source of
#    the Windows client compiled to an object (-c: the AArch64 back end runs), the front ends' and the Forge layer's
#    too (the layer when a JDK's <jni.h> is there), and tests/test_simd.c and tests/test_gl_soft.c linked into arm64
#    executables. The client itself is linked by the Makefile, not here, once "make deps CC=aarch64-w64-mingw32-clang"
#    has built the libraries for arm64 (tools/deps/aarch64-w64-windows-gnu): "make windows CC=aarch64-w64-mingw32-clang
#    EXE=build/slopcraft-arm64". Windows 10 on x64 cannot run arm64 programs, so nothing here is run.
# 2. The files whose code depends on the architecture - src/cpu.c (feature detection, a branch per system),
#    src/simd.c (the kernels), src/gl_soft.c (the vector fragment path) and src/gen_noise.c (the kernels' heaviest
#    caller) - for aarch64 and riscv64 Linux, FreeBSD and OpenBSD, against tools/unixcheck/libc (a declarations-only
#    C library, see its README) in place of the system's. aarch64 is compiled to objects. The bundled clang has no
#    RISC-V back end; when another clang on PATH has one (RVCC= names it, else the first clang that lists riscv64 in
#    --print-targets: the LLVM release for Windows does), riscv64 is compiled to objects with it, its own
#    <riscv_vector.h> included. Without one, riscv64 goes as far as LLVM IR (-S -emit-llvm): the whole front end -
#    the real RVV types, every intrinsic checked against the V extension of the function it is called from - and
#    clang's code generation, but no RISC-V machine code, and tools/unixcheck/riscv/riscv_vector.h stands in for the
#    header clang generates only when built with the RISC-V target. Twice either way: for rv64gc (the RVV paths
#    compiled for V function by function, picked at run time) and for rv64gcv (a build for V as a whole).
#    Linking any of these needs the target's C library and startup files (a sysroot), which this machine does not
#    have; the objects are as far as it goes.
#
# Every compile uses the build's warning flags; any warning or error is reported and makes the exit status 1.
cd "$(dirname "$0")/../.." || exit 1
ROOT=$(pwd -P)
TC=$(ls -d tools/llvm-mingw-*/bin 2>/dev/null | head -1)
[ -n "$TC" ] || { echo "archcheck: no tools/llvm-mingw-*/bin"; exit 1; }
PATH="$ROOT/$TC:$PATH"
export PATH
W="-std=c99 -O2 -Wall -Wextra -Wno-unused-parameter -Wmissing-prototypes -ffp-contract=off -Isrc"
OUT=build/archcheck
mkdir -p $OUT
bad=0
n=0

# try <label> <compiler and flags...>: run it, count it, report what it said
try() {
	label=$1; shift
	n=$((n + 1))
	if ! "$@" > $OUT/msg.txt 2>&1 || [ -s $OUT/msg.txt ]; then
		echo "archcheck: $label:"; sed 's/^/    /' $OUT/msg.txt; bad=$((bad + 1))
	fi
}

if [ "$1" != quick ]; then
	A=aarch64-w64-mingw32-clang
	D=$OUT/aarch64-w64-mingw32
	mkdir -p $D
	# the Windows client's sources: everything in src/ but the other systems' front ends and GLs
	for f in src/*.c src/tls/*.c; do
		case $f in
		src/platform_x11.c|src/platform_drm.c|src/audio_alsa.c|src/audio_sndio.c|src/drm_input_*.c|src/gl_egl.c) continue ;;
		src/platform_headless.c|src/gl_null.c) extra="-Isrc/headless -DSC_HEADLESS" ;;   # make headless
		src/gl_soft.c|src/platform_tty.c) extra="-Isrc/soft -DSC_SOFTGL -DSC_TTY" ;;      # make tty, without EGL
		*) extra= ;;
		esac
		try "aarch64-w64-mingw32 $f" $A $W -Itools/deps/include $extra -c $f -o $D/$(basename $f .c).o
	done
	JH=$(sh tools/gen/findjdk.sh 2>/dev/null)
	if [ -n "$JH" ] && [ -f "$JH/include/jni.h" ]; then
		for f in src/forge/*.c; do
			try "aarch64-w64-mingw32 $f" $A $W -DFORGE -I"$JH/include" -I"$JH/include/win32" -Itools/deps/include \
				-c $f -o $D/forge_$(basename $f .c).o
		done
	else
		echo "archcheck: no JDK - the Forge layer's sources not compiled"
	fi
	try "aarch64-w64-mingw32 link test_simd" $A $W tests/test_simd.c src/simd.c src/cpu.c src/util.c \
		-o $D/test_simd.exe -lws2_32
	try "aarch64-w64-mingw32 link test_gl_soft" $A $W -Isrc/soft tests/test_gl_soft.c src/gl_soft.c src/cpu.c src/util.c \
		-o $D/test_gl_soft.exe -lws2_32
	echo "archcheck: aarch64-w64-mingw32: $n compiles and links"
fi

m0=$n
U="-nostdlibinc -isystem tools/unixcheck/libc -isystem tools/unixcheck/riscv"
# a clang with the RISC-V back end, for riscv64 objects rather than IR
RV=${RVCC:-}
if [ -z "$RV" ]; then
	saveifs=$IFS; IFS=:
	for d in $PATH; do
		IFS=$saveifs
		for c in "$d/clang" "$d/clang.exe"; do
			[ -z "$RV" ] && [ -f "$c" ] && "$c" --print-targets 2>/dev/null | grep -q riscv64 && RV=$c
		done
	done
	IFS=$saveifs
fi
[ -z "$RV" ] || echo "archcheck: riscv64 to objects with $RV"
for t in aarch64-unknown-linux-gnu aarch64-unknown-freebsd aarch64-unknown-openbsd \
	riscv64-unknown-linux-gnu riscv64-unknown-freebsd riscv64-unknown-openbsd; do
	case $t in
	aarch64-*) marchs=- ;;
	*) marchs="rv64gc rv64gcv" ;;
	esac
	for m in $marchs; do
		case $m in
		-) mf=; how="-c"; ext=o ;;
		*) mf=-march=$m; how="-S -emit-llvm"; ext=ll ;;
		esac
		cc=clang; u=$U
		case $m in
		rv*) [ -z "$RV" ] || { cc=$RV; how="-c"; ext=o; u="-nostdlibinc -isystem tools/unixcheck/libc"; } ;;
		esac
		for f in src/cpu.c src/simd.c src/gen_noise.c src/gl_soft.c; do
			extra=
			[ $f = src/gl_soft.c ] && extra=-Isrc/soft
			try "$t $m $f" $cc --target=$t $mf $W $u $extra $how $f -o $OUT/$(basename $f .c).$ext
		done
	done
done
# the RVV paths really are compiled for V in the rv64gc build, and only they: the IR of simd.c names +v only on
# functions that carry CPU_RVV_TARGET
clang --target=riscv64-unknown-linux-gnu -march=rv64gc $W $U -S -emit-llvm src/simd.c -o $OUT/simd_rv64gc.ll 2>/dev/null
v=$(grep -c '^attributes #.*"target-features"="[^"]*+v[,"]' $OUT/simd_rv64gc.ll)
echo "archcheck: Unix aarch64 / riscv64: $((n - m0)) compiles; simd.c for rv64gc has $v attribute set(s) with +v"
[ "$v" -ge 1 ] || { echo "archcheck: simd.c for rv64gc has no function compiled for V"; bad=$((bad + 1)); }
rm -f $OUT/msg.txt
echo "archcheck: $n compiles, $bad with errors or warnings"
[ $bad -eq 0 ]
