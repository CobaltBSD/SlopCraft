#!/bin/sh
# tests/oracle/run.sh - the engine's world generation against Mojang's own 1.12.2 code, run headless (Oracle.java).
#
#   sh tests/oracle/run.sh build                           remap the client jar, compile the oracle and the engine side
#   sh tests/oracle/run.sh gen SEED DIM TYPE [OPTIONS]     generateChunk over 289 chunks: the 15x15 around the origin
#                                                          and 4x4 far out (600,-800), (-30000,20000), (1874990,-1874990),
#                                                          (-100000,-3)
#   sh tests/oracle/run.sh starts SEED DIM TYPE CX CZ R    the structure data files: generateChunk on every 16th chunk of
#                                                          the (32R+1)^2 around (CX, CZ), which reaches every start there
#   sh tests/oracle/run.sh pop SEED DIM TYPE CX CZ R       generation, population and cascades of the (2R+1)^2 chunks
#                                                          around (CX, CZ), asked for in the same order on both sides
#   sh tests/oracle/run.sh fixtures                        the values tests/test_gen.c's test_vanilla_fixtures pins
#   sh tests/oracle/run.sh debug                           the debug world's state grid at y 70 (ChunkGeneratorDebug's
#                                                          ALL_VALID_STATES) over every cell it covers, plus the floor
#
# Run from the project root after `make`: the engine side links every object the build left, with game.c compiled once
# more with its main renamed, as tests/run.sh's suites do, and with the flags that build recorded (build/.cflags for
# the compile, build/.libs for the link), so it links on any system the client does. Needs the Java 8 JDK (JAVA_HOME,
# or tools/jdk8* as tools/gen/findjdk.sh finds it), the client jar and its libraries under libraries/, tools/mcp, and
# Python 3 for tests/oracle/oracle.py. Writes only to build/oracle.
# Each comparison prints what differs and exits 1 when anything does.
cd "$(dirname "$0")/../.." || exit 1
O=build/oracle
mkdir -p $O
JDK=$(sh tools/gen/findjdk.sh)   # the Java 8 JDK (tools/jdk8u504-b01), the only Java supported
[ -n "$JDK" ] || { echo "oracle: no Java 8 JDK (set JAVA_HOME)" >&2; exit 1; }
case "$JDK" in /*|?:*) ;; *) JDK="$PWD/$JDK" ;; esac
case "$(uname -s)" in
MINGW*|MSYS*|CYGWIN*|Windows_NT)
  SEP=';'; P() { cygpath -m "$1"; }; EXE=.exe
  TC=$(ls -d tools/llvm-mingw-*/bin 2>/dev/null | head -1)   # the bundled toolchain, as tests/run.sh uses it
  [ -z "$TC" ] || PATH="$PWD/$TC:$PATH"
  CC=${CC:-clang} ;;
*) SEP=':'; P() { echo "$1"; }; EXE=; CC=${CC:-cc} ;;
esac
export PATH="$JDK/bin:$PATH"
PY=python3   # one that runs: Windows may have a python3 on PATH that only opens the Store
for p in python3 python; do "$p" -c 'import sys' >/dev/null 2>&1 && { PY=$p; break; }; done
CP="$(P $O/vanilla-mcp.jar)"
for j in $(sed -n '/^LIBS = /,/^$/p' java/Makefile | tr ' \t' '\n\n' | grep '\.jar$'); do CP="$CP$SEP$(P libraries/$j)"; done
CP="$CP$SEP$(P $O/cls)"
oracle() { java -Xmx3g -cp "$CP" Oracle "$@"; }
engine() { ./$O/oracle_engine$EXE "$@"; }
grid() {   # CX CZ R STEP: the (2R+1)^2 chunks STEP apart around (CX, CZ), x-major
  awk -v cx=$1 -v cz=$2 -v r=$3 -v s=$4 'BEGIN { for (x = cx - r * s; x <= cx + r * s; x += s) for (z = cz - r * s; z <= cz + r * s; z += s) print x, z }'
}

case "$1" in
build)
  mkdir -p $O/cls
  # the JDK's own ASM, in rt.jar (which only -XDignore.symbol.file lets javac see), and the ClassRemapper its 5.0 lacks
  javac -XDignore.symbol.file -nowarn -d $O/cls tests/oracle/Remap.java java/tools/jdk8/*.java || exit 1
  [ -f $O/vanilla-mcp.jar ] || java -cp $O/cls Remap libraries/com/mojang/minecraft/1.12.2/minecraft-1.12.2-client.jar tools/mcp $O/vanilla-mcp.jar || exit 1
  javac -nowarn -cp "$CP" -d $O/cls tests/oracle/Oracle.java > $O/javac.log 2>&1 || { cat $O/javac.log; exit 1; }
  if [ ! -f src/world.o ] || [ ! -s build/.cflags ] || [ ! -s build/.libs ]; then
    echo "oracle: no build to link against (src/world.o, build/.cflags and build/.libs) - run make first" >&2; exit 1
  fi
  BCF="$(cat build/.cflags) -Wno-missing-prototypes"
  $CC $BCF -Dmain=slopcraft_game_main -c src/game.c -o $O/game_nomain.o || exit 1
  OBJS=$(ls src/[a-z]*.o src/forge/*.o src/tls/*.o 2>/dev/null | grep -v '^src/game\.o$')
  $CC $BCF tests/oracle/oracle_engine.c $OBJS $O/game_nomain.o -o $O/oracle_engine$EXE $(cat build/.libs) -lm || exit 1
  echo "oracle: built" ;;
gen)
  t=$O/gen_$2_$3_$4
  { grid 0 0 7 1; for c in "600 -800" "-30000 20000" "1874990 -1874990" "-100000 -3"; do
      awk -v bx=${c% *} -v bz=${c#* } 'BEGIN { for (x = bx; x < bx + 4; x++) for (z = bz; z < bz + 4; z++) print x, z }'
    done; } > $t.txt
  oracle gen $2 $3 $4 $t.txt $t.v.bin 1 "$5" > $t.log 2>&1 || { tail $t.log; exit 1; }
  engine final $2 $3 $4 $t.txt $t.e.bin 1 "$5" || exit 1
  echo "== generateChunk, seed $2 dim $3 $4 $5"
  "$PY" tests/oracle/oracle.py records $t.v.bin $t.e.bin ;;
starts)
  t=$O/starts_$2_$3_$4_$5_$6; rm -rf $t.v $t.e
  grid $5 $6 $7 16 > $t.txt
  oracle starts $2 $3 $4 $t.txt $t.v > $t.log 2>&1 || { tail $t.log; exit 1; }
  engine starts $2 $3 $4 $t.txt $t.e > /dev/null || exit 1
  echo "== structure starts, seed $2 dim $3 $4 around $5,$6"
  "$PY" tests/oracle/oracle.py data $t.v $t.e ;;
pop)
  t=$O/pop_$2_$3_$4_$5_$6; rm -rf $t.v $t.e
  grid $5 $6 $7 1 > $t.txt
  oracle pop $2 $3 $4 $t.txt $t.v > $t.log 2>&1 || { tail $t.log; exit 1; }
  engine pop $2 $3 $4 $t.txt $t.e > /dev/null || exit 1
  "$PY" tests/oracle/oracle.py region $t.v $3 $t.v.bin > /dev/null && "$PY" tests/oracle/oracle.py region $t.e $3 $t.e.bin > /dev/null
  echo "== population, seed $2 dim $3 $4 around $5,$6 R $7"
  "$PY" tests/oracle/oracle.py pop $t.v.bin $t.e.bin ;;
fixtures)
  oracle fixtures 12345 2>&1 | grep -o 'fixture .*' ;;
debug)
  t=$O/debug
  oracle debugstates 0 $t.v.txt > $t.log 2>&1 || { tail $t.log; exit 1; }
  awk 'BEGIN { for (x = -1; x <= 10; x++) for (z = -1; z <= 10; z++) print x, z }' > $t.txt
  engine final 0 0 debug_all_block_states $t.txt $t.e.bin 1 "" || exit 1
  echo "== debug world"
  "$PY" tests/oracle/oracle.py debug $t.v.txt $t.e.bin ;;
*)
  sed -n '2,21p' "$0"; exit 2 ;;
esac
