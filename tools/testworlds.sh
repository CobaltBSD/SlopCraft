#!/bin/sh
# testworlds.sh - build build/testgame, the game directory the tests and the scripted runs use, from scratch.
#
# The tests never open 1.12.2/saves. They open copies and generated worlds under build/testgame/saves, and this
# script is the only thing that makes them. Run it once after a fresh checkout, and again whenever build/testgame
# has been cleaned away:
#
#     make                       # the tests link src/*.o, and so does this script
#     sh tools/testworlds.sh
#
# Options:
#   -f          rebuild every world, replacing what is already there
#   -n NAME     only that world (repeatable)
# Environment:
#   CC          compiler for tools/testworlds.c (default: the bundled llvm-mingw clang on Windows, else cc)
#   GAMEDIR     where to build the game directory (default: build/testgame)
#   MC_SAVES    where the user's own saves live  (default: 1.12.2/saves)
#   HALLOWEEN_SRC  the save the one copied world is copied from (default: the halloween backup under MC_SAVES)
#
# Every world is declared in tests/testworlds.h, which is also what the tests read, so the two cannot drift. Two
# kinds:
#
#   generated   flat_test, default_test, dragontest. tools/testworlds.c calls the same world_create_with() the game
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
#               the full save takes. The source is the user's own save, named by HALLOWEEN_SRC below; it is copied,
#               never opened in place, and never written to.

set -e

cd "$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"

GAMEDIR=${GAMEDIR:-build/testgame}
MC_SAVES=${MC_SAVES:-1.12.2/saves}
# The save "halloween" is copied from. Override HALLOWEEN_SRC to point at another vanilla 1.12.2 save; it has to be
# one a real client wrote (see above), and big enough that the region files around the origin hold entities.
HALLOWEEN_SRC=${HALLOWEEN_SRC:-$MC_SAVES/halloween - SolidState backup (question mark)}
# The region files copied out of it: the four around the origin. r.0.0 holds the spawn chunk (76,232) and the saved
# player position (229,258); the other three give the tests that walk into negative coordinates real chunks too.
HALLOWEEN_REGIONS="r.0.0.mca r.-1.0.mca r.0.-1.mca r.-1.-1.mca"

force=0
only=""
while [ $# -gt 0 ]; do
    case $1 in
        -f) force=1 ;;
        -n) shift; only="$only $1" ;;
        -h|--help) sed -n '2,37p' "$0"; exit 0 ;;
        *) echo "testworlds.sh: unknown argument '$1' (try -h)" >&2; exit 2 ;;
    esac
    shift
done

wanted() {
    [ -z "$only" ] && return 0
    for n in $only; do [ "$n" = "$1" ] && return 0; done
    return 1
}

mkdir -p "$GAMEDIR/saves" "$GAMEDIR/resourcepacks" build/tmp

if [ $force -eq 1 ]; then
    for w in flat_test default_test dragontest halloween; do
        wanted "$w" || continue
        rm -rf "$GAMEDIR/saves/$w"
    done
fi

# ---------------------------------------------------------------- generated worlds
# Same link line as a test's header recipe: everything in src, with game.c's main renamed out of the way.
if [ -z "$CC" ]; then
    if [ -x tools/llvm-mingw-20260908-ucrt-x86_64/bin/clang.exe ]; then
        CC="$PWD/tools/llvm-mingw-20260908-ucrt-x86_64/bin/clang"
    else
        CC=cc
    fi
fi
LIBS="-Ltools/deps/lib -lpng -lz -lvorbisfile -lvorbis -logg -lcrypto -lbcrypt -lcrypt32 -lluajit-5.1 -lm"
case $(uname -s 2>/dev/null) in
    MINGW*|MSYS*|CYGWIN*) SYSLIBS="-lopengl32 -lgdi32 -luser32 -lwinmm -lws2_32"; EXE=.exe ;;
    *)                    SYSLIBS="-lGL -lX11 -lpthread -ldl"; EXE= ;;
esac

if [ ! -f src/world.o ]; then
    echo "testworlds.sh: src/world.o is missing - run make first" >&2
    exit 1
fi

echo "building build/testworlds$EXE"
"$CC" -std=c99 -O2 -Isrc -Itools/deps/include -Dmain=slopcraft_game_main -c src/game.c -o build/tmp/game_nomain.o
# shellcheck disable=SC2046
"$CC" -std=c99 -O2 -Isrc -Itools/deps/include tools/testworlds.c $(find src -name '*.o' ! -name game.o) \
    build/tmp/game_nomain.o -o "build/testworlds$EXE" $SYSLIBS $LIBS

# It is run from build/, like the tests, so "." is the game directory's parent and the root is "..".
(cd build && "./testworlds$EXE" .. $only) || true

# ---------------------------------------------------------------- copied worlds
if wanted halloween; then
    dst="$GAMEDIR/saves/halloween"
    if [ -f "$dst/level.dat" ]; then
        echo "have    halloween      (already copied; -f replaces it)"
    elif [ ! -f "$HALLOWEEN_SRC/level.dat" ]; then
        echo >&2
        echo "testworlds.sh: cannot find the save to copy \"halloween\" from:" >&2
        echo "    $HALLOWEEN_SRC" >&2
        echo "  test_core, test_mobs and test_deflate need region files and a level.dat that a real vanilla 1.12.2" >&2
        echo "  client wrote; nothing we generate can stand in for them. Point HALLOWEEN_SRC at such a save:" >&2
        echo "    HALLOWEEN_SRC='1.12.2/saves/<some world>' sh tools/testworlds.sh -n halloween" >&2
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
echo "$GAMEDIR/saves:"
du -sh "$GAMEDIR"/saves/* 2>/dev/null || ls -l "$GAMEDIR/saves"
