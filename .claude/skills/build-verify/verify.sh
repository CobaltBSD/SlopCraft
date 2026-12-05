#!/bin/sh
# verify.sh [suite ...] - the full check of the tree before a commit.
#
# Line endings and parity citations, every front end built with no warnings, the platform and documentation checks,
# the test suites (all of them, or the ones named) and the manual. One line per step; the last line is
# "VERIFY: ok" or "VERIFY: FAILED: <steps>". Logs go to build/tmp/verify/. Exits non-zero when a step failed.
#
# One heavy job at a time: do not run this beside another build of the same tree.

cd "$(dirname "$0")/../../.." || exit 1
for d in tools/llvm-mingw-*/bin; do [ -d "$d" ] && PATH="$PWD/$d:$PATH"; done
export PATH
L=build/tmp/verify
mkdir -p "$L"
HERE=.claude/skills
if python3 -c "" > /dev/null 2>&1; then PY=python3; else PY=python; fi
J=${JOBS_N:-4}
bad=

fail() { bad="$bad $1"; }

# 1. line endings: a tracked text file with CRLF in the working tree breaks the build on OpenBSD
n=$(git ls-files --eol | awk '$1 == "i/lf" && ($2 == "w/crlf" || $2 == "w/mixed")' | wc -l | tr -d ' ')
echo "line endings: $n file(s) with CRLF"
[ "$n" = 0 ] || { git ls-files --eol | awk '$1 == "i/lf" && ($2 == "w/crlf" || $2 == "w/mixed") { print "   " $NF }'; fail crlf; }

# 2. parity citations: stable, and none that points at unrelated code
$PY tools/gen/parity_cite.py --check > "$L/cite.log" 2>&1
tail -1 "$L/cite.log" | cut -c1-90
grep -q ' 0 would change' "$L/cite.log" && grep -q ' 0 unresolved' "$L/cite.log" || fail parity_cite
PYTHONIOENCODING=utf-8 $PY $HERE/parity-docs/cite_check.py . > "$L/cite_check.log" 2>&1
tail -1 "$L/cite_check.log"
grep -q ' 0 suspicious' "$L/cite_check.log" || fail cite_check

# 3. the builds; the client last, so the suites link the client's objects
build() { # step name, then the make command
	s=$1; shift
	"$@" > "$L/build_$s.log" 2>&1
	rc=$?
	w=$(grep -c 'warning:' "$L/build_$s.log")
	echo "build $s: rc=$rc warnings=$w"
	[ $rc -eq 0 ] && [ "$w" = 0 ] || fail "build_$s"
}
build headless make headless
build server make server
build tty env TTY_GL=soft make tty
build forge make -j"$J" FORGE=yes
build client make -j"$J"

# 4. the platform and documentation checks
make unixcheck > "$L/unixcheck.log" 2>&1 || fail unixcheck
tail -1 "$L/unixcheck.log" | cut -c1-110
make envcheck > "$L/envcheck.log" 2>&1 || fail envcheck
tail -1 "$L/envcheck.log" | cut -c1-110

# 5. the suites
sh tests/run.sh "$@" > "$L/tests.log" 2>&1
rc=$?
total=$(sed -n '/^==== summary/,$p' "$L/tests.log" | grep -c ': rc=')
ok=$(sed -n '/^==== summary/,$p' "$L/tests.log" | grep -c 'rc=0 0 FAIL-lines')
echo "suites: $ok of $total passed (rc=$rc)"
sed -n '/^==== summary/,$p' "$L/tests.log" | grep ': rc=' | grep -v 'rc=0 0 FAIL-lines' | sed 's/^/   /'
skipped=$(grep -c 'skipped' "$L/tests.log")
[ "$skipped" = 0 ] || echo "   $skipped line(s) say \"skipped\": grep skipped $L/tests.log"
[ $rc -eq 0 ] && [ "$ok" = "$total" ] && [ "$total" != 0 ] || fail suites

# 6. the manual
if make docs > "$L/docs.log" 2>&1; then
	u=$(grep -ci 'undefined' docs/manual/build/manual.log 2>/dev/null)
	echo "docs: built, ${u:-?} undefined reference line(s)"
	[ "${u:-1}" = 0 ] || fail docs_refs
else
	echo "docs: FAILED (see $L/docs.log; needs Python 3 and LaTeX)"
	fail docs
fi

if [ -z "$bad" ]; then echo "VERIFY: ok"; exit 0; fi
echo "VERIFY: FAILED:$bad"
exit 1
