#!/bin/sh
# Builds SlopCraft.
#   Windows (Git Bash): uses the bundled llvm-mingw toolchain and mingw32-make.
#   OpenBSD (primary Unix target) and other Unix: uses gmake when present, otherwise compiles directly with cc
#   (OpenBSD's make is not GNU make, so a plain "make" will not work with the Makefile).
# Usage: ./build.sh [extra make args]
cd "$(dirname "$0")" || exit 1

if [ -d tools/llvm-mingw-20260908-ucrt-x86_64/bin ]; then
    PATH="$PWD/tools/llvm-mingw-20260908-ucrt-x86_64/bin:$PATH"
    export PATH
    exec mingw32-make CC=clang PLATFORM=win32 -j"$(nproc 2>/dev/null || echo 4)" "$@"
fi

jobs=$( (getconf NPROCESSORS_ONLN || sysctl -n hw.ncpuonline || sysctl -n hw.ncpu || nproc) 2>/dev/null || echo 4)

if command -v gmake >/dev/null 2>&1; then
    exec gmake -j"$jobs" "$@"
fi
if make --version 2>/dev/null | grep -q "GNU Make"; then
    exec make -j"$jobs" "$@"
fi

# No GNU make: compile every source directly.
CC=${CC:-cc}
CFLAGS="${CFLAGS:--O2 -g} -std=c99 -Wall -Wextra -Wno-unused-parameter -Isrc"
LIBS="-lX11 -lGL -lm -lpthread"
case $(uname -s) in
OpenBSD|NetBSD)
    AUDIO=${AUDIO:-sndio}
    LIBS="$LIBS -lsndio -L/usr/X11R6/lib -L/usr/local/lib"
    CFLAGS="$CFLAGS -I/usr/X11R6/include -I/usr/local/include"
    ;;
*)
    AUDIO=${AUDIO:-alsa}
    LIBS="$LIBS -lasound"
    CFLAGS="$CFLAGS -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE"
    ;;
esac

mkdir -p build/obj || exit 1
srcs=""
for f in src/*.c; do
    case $f in
    src/platform_*.c|src/audio_*.c) continue ;;
    esac
    srcs="$srcs $f"
done
srcs="$srcs src/platform_x11.c src/audio_$AUDIO.c"

echo "building with $CC (audio: $AUDIO, $jobs jobs)"
pids=""
running=0
fail=0
for f in $srcs; do
    o="build/obj/$(basename "${f%.c}").o"
    if [ -f "$o" ] && [ "$o" -nt "$f" ] && [ -z "$(find src \( -name '*.h' -o -name '*.inc' \) -newer "$o" 2>/dev/null)" ]; then
        continue
    fi
    $CC $CFLAGS -c "$f" -o "$o" &
    pids="$pids $!"
    running=$((running + 1))
    if [ "$running" -ge "$jobs" ]; then
        for p in $pids; do wait "$p" || fail=1; done
        pids=""
        running=0
    fi
done
for p in $pids; do wait "$p" || fail=1; done
[ "$fail" -eq 0 ] || { echo "build failed"; exit 1; }

objs=""
for f in $srcs; do objs="$objs build/obj/$(basename "${f%.c}").o"; done
$CC $CFLAGS -o build/slopcraft $objs $LIBS || exit 1
echo "built build/slopcraft"
