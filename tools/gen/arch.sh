#!/bin/sh
# arch.sh CC "CFLAGS" - the architecture a build is for, and the flags that architecture's vector code needs, for the
# Makefile's platform targets (the ARCH line in each). Run from the project root. Prints two shell assignments on
# stdout for the Makefile to eval -
#
#	arch=aarch64; arch_flags=''
#
# - and says on stderr what the build's vector paths will be. The architecture is the compiler's target (cc
# -dumpmachine: what a cross compiler builds for, which uname -m cannot know), or uname -m when the compiler does not
# say. Both go into the build/.mode stamp, so objects compiled for one architecture are never linked into another.
#
#   x86_64 (amd64)    no flags. SSE2 is the baseline every x86_64 CPU has; SSSE3 and AVX paths are compiled with
#                     function-level target attributes and picked at run time (src/cpu.c). No -march: the binary
#                     runs on any x86_64.
#   aarch64 (arm64)   no flags. NEON is the baseline every arm64 CPU has, as SSE2 is x86_64's.
#   riscv64           V is optional. Where the compiler can compile one function for V while the rest of the
#                     program stays rv64gc (target("arch=+v"): clang 19, gcc 15 and on - src/cpu.h decides by
#                     version), the RVV paths are built that way and picked at run time where the kernel enables V.
#                     This compiles one such function with the compiler and flags given, and when that fails adds
#                     -DSC_NO_RVV, so an older compiler builds the portable C instead of failing. A build for V as a
#                     whole - CFLAGS with -march=rv64gcv, which defines __riscv_vector - always has the RVV paths,
#                     and its binary needs V.
#   anything else     no flags, the portable C everywhere.
#
# Kept out of the Makefile for the reason tools/gen/forge.sh is: the Windows recipes are near the 8 kB limit of
# the make bundled with the toolchain.
cc=$1
cflags=$2

say() { echo "make: $*" >&2; }

arch=`$cc -dumpmachine 2>/dev/null | sed 's/-.*//'`
[ -n "$arch" ] || arch=`uname -m 2>/dev/null`
flags=
case "$arch" in
x86_64|amd64)
	arch=x86_64
	say "architecture x86_64: SSE2 vector paths, SSSE3 and AVX ones where the CPU has them" ;;
aarch64|arm64)
	arch=aarch64
	say "architecture aarch64: NEON vector paths" ;;
riscv64)
	mkdir -p build
	src=build/.archprobe.c
	obj=build/.archprobe.o
	# the probe: cpu.h decides whether the RVV paths are in (SC_RVV), and one of them must then compile
	printf '\043include "cpu.h"\n\043if SC_RVV\n\043include <riscv_vector.h>\nCPU_RVV_TARGET int probe(const int *p) { return __riscv_vmv_x_s_i32m1_i32(__riscv_vle32_v_i32m1(p, 4)); }\n\043endif\nint main(void) { return 0; }\n' > "$src"
	if $cc $cflags -c "$src" -o "$obj" >/dev/null 2>&1; then
		if printf '\043include "cpu.h"\n\043if !SC_RVV\n\043error none\n\043endif\n' | $cc $cflags -x c -fsyntax-only - >/dev/null 2>&1; then
			say "architecture riscv64: RVV vector paths, used where the CPU has V and the kernel enables it"
		else
			say "architecture riscv64: no RVV paths with this compiler (it needs clang 19 or gcc 15, or -march=rv64gcv)"
		fi
	else
		flags=" -DSC_NO_RVV"   # the leading space: the Makefile appends it to other flags
		say "architecture riscv64: $cc cannot compile the RVV paths here; building the portable C instead"
	fi
	rm -f "$src" "$obj" ;;
*)
	say "architecture ${arch:-unknown}: no vector paths written for it; the portable C everywhere" ;;
esac
echo "arch=$arch; arch_flags='$flags'"
