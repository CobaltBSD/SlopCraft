#!/bin/sh
# pgo.sh CC 'RELEASE_CFLAGS' - how "make pgo" instruments, merges and uses a profile with this compiler, checked on a
# small program before the client is built. Run from the project root after "make pgo" has made build/pgo. Prints
# shell assignments on stdout for the Makefile to eval -
#
#	gen='-fprofile-instr-generate=train-%p.profraw'      the training build's extra compile and link flags
#	use='-fprofile-instr-use=build/pgo/merged.profdata ...'   the optimised build's
#	pgo_ld='build/pgo/profshim.o'                        an object the training build links (usually empty)
#	profdata='/usr/local/llvm19/bin/llvm-profdata'       clang's merger (empty for gcc)
#
# - and nothing else; messages go to stderr, and a compiler that cannot do it stops "make pgo" here, with the reason,
# before minutes of building.
#
# clang: -fprofile-instr-generate, on the compile and on the link alike - the link goes through the same clang
# driver with the same flag (the Makefile's link line carries CFLAGS), so the driver adds its own profile runtime
# (libclang_rt.profile) to it; the runtime is never named here. llvm-profdata then merges the .profraw files, and
# -fprofile-instr-use reads the result. Two things go wrong in practice, and the probe below catches both:
#
#   - the runtime does not match the compiler. The linker then reports undefined symbols of the runtime's own:
#     __llvm_profile_begin_bitmap and __llvm_profile_end_bitmap, the bounds of the MC/DC bitmap section LLVM 18
#     added, which the runtime's writer asks for and its per-system part must define. The part that registers the
#     sections at run time (InstrProfilingPlatformOther.c - what OpenBSD's clang uses) has lacked them in some
#     releases, and so does a runtime of another release. Without -fcoverage-mcdc no function has a bitmap, so
#     the section is empty and its bounds are two null pointers: when those (or the vtable-profile bounds LLVM 19
#     added, which likewise nothing here produces) are the only symbols missing, the training build links
#     build/pgo/profshim.o, which defines them so - weak, so that a runtime that has them wins - and says so. Any
#     other missing symbol stops here, with the linker's words.
#   - llvm-profdata from another LLVM release than clang cannot read its .profraw files (OpenBSD's base clang and
#     the ports' llvm-profdata, say). The merger is looked for as LLVM_PROFDATA, then beside the compiler, then as
#     llvm-profdata-<clang's major version>, then /usr/local/llvm<major>/bin (OpenBSD's devel/llvm), then
#     llvm-profdata on PATH, and the first that merges the probe's profile is the one used.
#
# gcc: -fprofile-generate writes a .gcda beside every object, which -fprofile-use finds there; no merger. The same
# probe runs, so a gcc without its libgcov says so here too.
set -e
cc=$1
flags=$2
dir=build/pgo/probe
say() { echo "make pgo: $*" >&2; }
die() { echo "make pgo: $*" >&2; exit 1; }

rm -rf "$dir"; mkdir -p "$dir"
cat > "$dir/t.c" <<'EOF'
#include <stdio.h>
static int work(int n) { int s = 0; for (int i = 0; i < n; i++) s += i % 7 ? i : -i; return s; }
int main(int argc, char **argv) { (void)argv; printf("%d\n", work(1000 + argc)); return 0; }
EOF
exe=$dir/t
case `uname -s` in MINGW*|MSYS*|CYGWIN*|Windows_NT) exe=$dir/t.exe ;; esac

clang=
"$cc" --version 2>/dev/null | grep clang >/dev/null && clang=1

if [ -z "$clang" ]; then
	gen='-fprofile-generate -fprofile-update=prefer-atomic'
	use='-fprofile-use -fprofile-partial-training -Wno-missing-profile'
	# shellcheck disable=SC2086
	"$cc" $flags $gen "$dir/t.c" -o "$exe" > "$dir/link.log" 2>&1 ||
		{ tail -n 20 "$dir/link.log" >&2; die "$cc cannot build with $gen (above; $dir/link.log)"; }
	"$exe" > /dev/null || die "the instrumented probe $exe did not run"
	say "$cc: -fprofile-generate, the .gcda files beside the objects"
	echo "gen='$gen'; use='$use'; pgo_ld=''; profdata=''"
	exit 0
fi

gen='-fprofile-instr-generate=train-%p.profraw'
use='-fprofile-instr-use=build/pgo/merged.profdata -Wno-profile-instr-out-of-date -Wno-profile-instr-unprofiled'
pgo_ld=
pgen="-fprofile-instr-generate=$dir/t-%p.profraw"
link() { # [extra objects]: the probe, built and linked as the training build will be
	# shellcheck disable=SC2086
	"$cc" $flags $pgen "$dir/t.c" "$@" -o "$exe" > "$dir/link.log" 2>&1
}
if ! link; then
	# ld.lld: "undefined symbol: NAME"; GNU ld: "undefined reference to `NAME'"
	missing=`sed -n 's/.*undefined[^_]*\(__llvm_profile_[A-Za-z0-9_]*\).*/\1/p' "$dir/link.log" | sort -u`
	other=
	for s in $missing; do
		case $s in
		__llvm_profile_begin_bitmap|__llvm_profile_end_bitmap) ;;
		__llvm_profile_begin_vtables|__llvm_profile_end_vtables) ;;
		__llvm_profile_begin_vtabnames|__llvm_profile_end_vtabnames) ;;
		*) other="$other $s" ;;
		esac
	done
	if [ -z "$missing" ] || [ -n "$other" ]; then
		tail -n 20 "$dir/link.log" >&2
		die "$cc cannot link a program built with -fprofile-instr-generate (above; $dir/link.log). Its profile
  runtime (libclang_rt.profile) is missing or is not this clang's own - a clang and a compiler-rt of different
  LLVM releases. Install the matching one, or build with gcc (make pgo CC=gcc, or egcc on OpenBSD), or without a
  profile (make release)."
	fi
	{
		echo '/* make pgo (tools/gen/pgo.sh): the section bounds this clang'"'"'s profile runtime does not define, for a'
		echo ' * build with nothing in those sections (no -fcoverage-mcdc, no vtable profiling): empty, so null. Weak, so'
		echo ' * that a runtime which does define them wins. */'
		for s in $missing; do
			echo "__attribute__((weak)) char *$s(void);"
			echo "__attribute__((weak)) char *$s(void) { return 0; }"
		done
	} > build/pgo/profshim.c
	"$cc" -O2 -c build/pgo/profshim.c -o build/pgo/profshim.o ||
		die "could not compile build/pgo/profshim.c"
	link build/pgo/profshim.o || { tail -n 20 "$dir/link.log" >&2; die "$cc cannot link a profiling build even so ($dir/link.log)"; }
	pgo_ld=build/pgo/profshim.o
	say "$cc's profile runtime has no" $missing "- the runtime's own per-system part lacks them (InstrProfilingPlatformOther.c in some LLVM releases) or it is another release's."
	say "  The training build links build/pgo/profshim.o, which defines them as an empty section, as they are without -fcoverage-mcdc."
fi
"$exe" > /dev/null || die "the instrumented probe $exe did not run"
ls "$dir"/t-*.profraw > /dev/null 2>&1 || die "the instrumented probe wrote no .profraw ($dir)"

major=`"$cc" --version 2>/dev/null | sed -n 's/.*clang version \([0-9][0-9]*\).*/\1/p' | sed -n 1p`
ccdir=`command -v "$cc" 2>/dev/null || :`
ccdir=`dirname "$ccdir"`
profdata=
for p in "$LLVM_PROFDATA" "$ccdir/llvm-profdata" "llvm-profdata-$major" "/usr/local/llvm$major/bin/llvm-profdata" llvm-profdata; do
	[ -n "$p" ] || continue
	command -v "$p" > /dev/null 2>&1 || continue
	if "$p" merge -o "$dir/t.profdata" "$dir"/t-*.profraw > "$dir/merge.log" 2>&1; then profdata=`command -v "$p"`; break; fi
	say "$p cannot read $cc's profile (`head -n 1 "$dir/merge.log"`)"
done
[ -n "$profdata" ] || die "no llvm-profdata that reads $cc's profiles: install the llvm-profdata of clang $major (OpenBSD:
  pkg_add llvm%$major; Debian: apt install llvm-$major) or name it with LLVM_PROFDATA=, or build with gcc (make pgo CC=gcc)"
# shellcheck disable=SC2086
"$cc" $flags -fprofile-instr-use="$dir/t.profdata" -c "$dir/t.c" -o "$dir/t.o" > "$dir/use.log" 2>&1 ||
	{ tail -n 20 "$dir/use.log" >&2; die "$cc does not take the profile $profdata merged ($dir/use.log)"; }
say "$cc: -fprofile-instr-generate, merged by $profdata"
echo "gen='$gen'; use='$use'; pgo_ld='$pgo_ld'; profdata='$profdata'"
