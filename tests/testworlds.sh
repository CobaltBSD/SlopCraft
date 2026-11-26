#!/bin/sh
# testworlds.sh - build build/testgame, the game directory the tests and the scripted runs use, from scratch.
#
# The tests never open the user's own saves. They open copies and generated worlds under build/testgame/saves, and
# this script is the only thing that makes them. Run it once after a fresh checkout, and again whenever
# build/testgame has been cleaned away:
#
#     make                       # this script links the objects the build left in src/, as tests/run.sh does
#     SAVES=~/mc/saves sh tests/testworlds.sh    # SAVES: only to copy halloween, see below
#
# Options:
#   -f          rebuild every world, replacing what is already there
#   -n NAME     only that world (repeatable)
# Environment:
#   CC          compiler for tests/testworlds.c (default: the bundled llvm-mingw clang on Windows, else cc)
#   SAVES       the saves/ folder of the user's own game directory, which the one copied world comes from. No
#               default: the game directory is wherever the user runs the game, so only they can say. Needed
#               only while build/testgame/saves/halloween is missing; without it that world is an error.
#   HALLOWEEN_SRC  the save the copied world is copied from (default: the halloween backup under SAVES)
#
# Where the worlds go is not an option: tests/testworlds.h names build/testgame/saves, and the tests read it there.
#
# Every world is declared in tests/testworlds.h, which is also what the tests read, so the two cannot drift. Two
# kinds:
#
#   generated   flat_test, default_test, dragontest. tests/testworlds.c calls the same world_create_with() the game
#               does, with the seed / generator / generatorOptions pinned in the header. Only level.dat is written
#               (a few hundred bytes); the tests generate the chunks they touch on demand and never save them.
#               Reproducible on any machine, which is the point.
#
#   copied      halloween, and only halloween. Three tests need output that a real vanilla 1.12.2 client wrote and
#               that we therefore cannot generate:
#                 - test_core round-trips its level.dat through our NBT reader and writer byte for byte;
#                 - test_mobs scans its region files for chunks with entities, loads them and writes the entity
#                   list back, and requires the bytes to be identical to what the client wrote;
#                 - test_deflate uses every chunk in every region file as a zlib oracle (vanilla's Deflater output).
#               It is a SUBSET: level.dat, data/ and the four region files around the origin, which cover the spawn
#               chunk, the saved player position and the chunk ranges the tests load - about 20 MB out of the 3.4 GB
#               the full save takes. The source is the user's own save, named by SAVES or HALLOWEEN_SRC; it is
#               copied, never opened in place, and never written to.
#
# How it links. tests/testworlds.c is linked with every object of the last build (game.c compiled once more with its
# main renamed), with the flags that build recorded: build/.cflags for the compile (the system's include paths, the
# libraries' -I and -DSC_HAVE_*, the Forge layer's -DFORGE) and build/.libs for the link (the platform's libraries,
# the audio backend, OpenSSL's -lssl -lcrypto, LuaJIT and the speed libraries when the build had them). Nothing is
# guessed per system, so it links wherever the client linked.

set -e

start_dir=$PWD    # SAVES and HALLOWEEN_SRC are as the caller typed them, relative to where it was run
cd "$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd -P)"

TESTGAME=build/testgame
SAVES=${SAVES:-}
# The save "halloween" is copied from. Override HALLOWEEN_SRC to point at another vanilla 1.12.2 save; it has to be
# one a real client wrote (see above), and big enough that the region files around the origin hold entities.
if [ -z "${HALLOWEEN_SRC:-}" ] && [ -n "$SAVES" ]; then
    HALLOWEEN_SRC="$SAVES/halloween - SolidState backup (question mark)"
fi
HALLOWEEN_SRC=${HALLOWEEN_SRC:-}
case $HALLOWEEN_SRC in
    ''|/*|[A-Za-z]:*) ;;
    *) HALLOWEEN_SRC="$start_dir/$HALLOWEEN_SRC" ;;
esac
# The region files copied out of it: the four around the origin. r.0.0 holds the spawn chunk (76,232) and the saved
# player position (229,258); the other three give the tests that walk into negative coordinates real chunks too.
HALLOWEEN_REGIONS="r.0.0.mca r.-1.0.mca r.0.-1.mca r.-1.-1.mca"

force=0
only=""
while [ $# -gt 0 ]; do
    case $1 in
        -f) force=1 ;;
        -n) [ $# -ge 2 ] || { echo "testworlds.sh: -n needs a world name (try -h)" >&2; exit 2; }
            shift; only="$only $1" ;;
        -h|--help) sed -n '2,46p' "$0"; exit 0 ;;
        *) echo "testworlds.sh: unknown argument '$1' (try -h)" >&2; exit 2 ;;
    esac
    shift
done
for n in $only; do
    case $n in
        flat_test|default_test|dragontest|halloween) ;;
        *) echo "testworlds.sh: no world called '$n' (tests/testworlds.h declares flat_test, default_test," \
                "dragontest and halloween)" >&2; exit 2 ;;
    esac
done

wanted() {
    [ -z "$only" ] && return 0
    for n in $only; do [ "$n" = "$1" ] && return 0; done
    return 1
}

# ---------------------------------------------------------------- what the last build recorded
if [ ! -f src/world.o ] || [ ! -s build/.libs ] || [ ! -s build/.cflags ]; then
    echo "testworlds.sh: no build to link against (src/world.o, build/.libs and build/.cflags) - run make first" >&2
    exit 1
fi
case $(uname -s 2>/dev/null) in
    MINGW*|MSYS*|CYGWIN*|Windows_NT)
        tc=$(ls -d tools/llvm-mingw-*/bin 2>/dev/null | head -1)
        [ -z "$tc" ] || { PATH="$PWD/$tc:$PATH"; export PATH; }
        CC=${CC:-clang}; EXE=.exe ;;
    *)  CC=${CC:-cc}; EXE= ;;
esac
BUILD_CFLAGS="$(cat build/.cflags) -Wno-missing-prototypes"
BUILD_LIBS="$(cat build/.libs) -lm"
OBJS=$(ls src/[a-z]*.o src/forge/*.o src/tls/*.o 2>/dev/null | grep -v '^src/game\.o$')

mkdir -p "$TESTGAME/saves" "$TESTGAME/resourcepacks" build/tmp

if [ $force -eq 1 ]; then
    for w in flat_test default_test dragontest halloween; do
        wanted "$w" || continue
        rm -rf "$TESTGAME/saves/$w"
    done
fi

# ---------------------------------------------------------------- generated worlds
echo "building build/testworlds$EXE"
# shellcheck disable=SC2086
"$CC" $BUILD_CFLAGS -Dmain=slopcraft_game_main -c src/game.c -o build/tmp/game_nomain_tw.o
# shellcheck disable=SC2086
"$CC" $BUILD_CFLAGS tests/testworlds.c $OBJS build/tmp/game_nomain_tw.o -o "build/testworlds$EXE" $BUILD_LIBS

# It is run from build/, like the tests, so "." is the game directory's parent and the root is "..".
(cd build && "./testworlds$EXE" .. $only) || true

# ---------------------------------------------------------------- copied worlds
if wanted halloween; then
    dst="$TESTGAME/saves/halloween"
    if [ -f "$dst/level.dat" ]; then
        echo "have    halloween      (already copied; -f replaces it)"
    elif [ -z "$HALLOWEEN_SRC" ]; then
        echo >&2
        echo "testworlds.sh: $TESTGAME needs \"halloween\", a copy of one of your own vanilla 1.12.2 saves, and" >&2
        echo "  no source was given. Name the saves/ folder of your game directory (the save copied is" >&2
        echo "  \"halloween - SolidState backup (question mark)\"), or the save itself:" >&2
        echo "    SAVES=/path/to/your/game/saves sh tests/testworlds.sh -n halloween" >&2
        echo "    HALLOWEEN_SRC='/path/to/your/game/saves/<some world>' sh tests/testworlds.sh -n halloween" >&2
        echo "  (make testworlds SAVES=... does the same.) It is copied, never written to." >&2
        echo >&2
        exit 1
    elif [ ! -f "$HALLOWEEN_SRC/level.dat" ]; then
        echo >&2
        echo "testworlds.sh: cannot find the save to copy \"halloween\" from:" >&2
        echo "    $HALLOWEEN_SRC" >&2
        echo "  test_core, test_mobs and test_deflate need region files and a level.dat that a real vanilla 1.12.2" >&2
        echo "  client wrote; nothing we generate can stand in for them. Point HALLOWEEN_SRC at such a save:" >&2
        echo "    HALLOWEEN_SRC='/path/to/your/game/saves/<some world>' sh tests/testworlds.sh -n halloween" >&2
        echo >&2
        exit 1
    else
        echo "copying halloween      from \"$HALLOWEEN_SRC\""
        mkdir -p "$dst/region"
        cp -p "$HALLOWEEN_SRC/level.dat" "$dst/level.dat"
        cp -Rp "$HALLOWEEN_SRC/data" "$dst/data"
        for r in $HALLOWEEN_REGIONS; do
            [ -f "$HALLOWEEN_SRC/region/$r" ] || { echo "  note: $r is not in the source save, skipping"; continue; }
            cp -p "$HALLOWEEN_SRC/region/$r" "$dst/region/$r"
        done
        # The copy is read-only to the tests; drop the things that would make it look like a live world.
        rm -f "$dst/session.lock" "$dst/level.dat_old"
    fi
fi

echo
echo "$TESTGAME/saves:"
du -sh "$TESTGAME"/saves/* 2>/dev/null || ls -l "$TESTGAME/saves"
