#!/bin/sh
# forge.sh MAKE [FORGE [CC EXE]] - "is the optional Forge compatibility layer in this build?", for the Makefile's
# FORGE_PROBE.
#
# Run from the project root with the make command, the Makefile's FORGE setting (auto, yes or no; empty is auto), and
# the compiler and the executable the front end links. It prints three shell assignments on stdout for the Makefile
# to read back -
#
#	forge_obj='src/forge/forge_main.o src/forge/forge_jvm.o src/forge/forge_bridge.o src/forge/forge_ext.o'
#	forge_flags='-DFORGE -I<jdk>/include -I<jdk>/include/win32'
#	forge_ld='-Wl,-z,wxneeded -Wl,-z,nobtcfi'
#
# - all empty when the layer is left out, and says which it was on stderr. forge_ld is for the link line, and empty but
# on OpenBSD: the link flags of a client with the JVM inside it (tools/gen/jvmlink.sh), and the executable is then
# removed so that it is linked again with them - the Makefile's link rule depends on the objects only. Nothing else is
# printed on stdout, because the caller reads all of it. It exits non-zero, which stops the build, only for FORGE=yes
# when the layer cannot be had (no JDK, or a Java half that does not build) and for a FORGE value it does not know.
#
#	FORGE=auto	the default: the layer is in when there is a Java 8 JDK, left out (and said so) when not
#	FORGE=yes	the layer is required: no JDK, or a Java half that will not build, stops the build
#	FORGE=no	the layer is left out, JDK or not
#
# It is the one switch for every front end - make, make windows/linux/openbsd/..., make headless, make tty and make
# drm all run this the same way (the dedicated server has no Forge layer: make server refuses FORGE=yes and leaves
# the layer out otherwise) - and the setting is part of build/.mode, so changing it rebuilds what it changes.
#
# WHY THIS IS A FILE AND NOT A MACRO. Everything else the build probes for is a shell fragment inside the
# Makefile, and this was too, until the windows target's recipe - one string, REQUIRE and MODE and this and the
# front end all expanded into it - went past 8 kB, which is where the make bundled with the Windows toolchain
# truncates a recipe and the shell then reports "unexpected end of file". See the note above MODE in the
# Makefile. A few lines there and the rest here is what keeps that recipe inside the limit.
#
# WHAT IT LOOKS FOR. A JDK, because the layer costs a JDK twice: src/forge/*.c include <jni.h>, and the Java
# half (build/slopcraft-forge.jar, the shim mods are loaded against) is compiled by javac - forge_boot will not
# start without it. tools/gen/findjdk.sh chooses it, the same choice as java/Makefile: JAVA_HOME, then a bundled
# tools/jdk*, then the system's - only a Java 8 JDK whose javac runs here. Every directory under include/ goes on
# the include path, which is how the per-system jni_md.h (include/win32, include/linux, include/openbsd) is found
# without naming the system.
#
# THE JAVA HALF is built here, as part of the build, whenever the layer is in and the jar is missing or out of date:
# the full shim and the test mods built against it (java/Makefile's full and full-mods, two makes one after the
# other - full-mods compiles against what full deletes and rewrites) when the vanilla jar, tools/mcp and Forge's jars
# are there, and the loader-only shim and its test mods (java/Makefile's default) when they are not. "Out of date" is
# build/.forge-java, a stamp of which of the two was built and of a checksum of every file under java/: a content
# checksum rather than file times, because a tree copied to another machine (cp without -p) gets new times in no
# particular order. The full build takes a few minutes; nothing in an ordinary edit-build-run cycle outside java/
# sets it off. A Java half built by hand (make -f java/Makefile ROOT=. ...) leaves the stamp alone, so the next
# build of the client builds it once more; remove build/.forge-java to force a rebuild.
set -e
MAKE=${1:-make}
mode=${2:-auto}
cc=${3:-cc}
exe=${4:-build/slopcraft}

say() { echo "make: $*" >&2; }
none() { echo "forge_obj=''; forge_flags=''; forge_ld=''"; exit 0; }

case "$mode" in
auto|yes|no) ;;
*) say "FORGE=$mode is not one of auto, yes, no"; exit 1 ;;
esac

if [ "$mode" = no ]; then
	say "Forge layer: left out (FORGE=no), so a .jar in mods/ is ignored"
	none
fi

jh=`sh tools/gen/findjdk.sh`

if [ ! -f "$jh/include/jni.h" ]; then
	if [ "$mode" = yes ]; then
		say "FORGE=yes: no Java 8 JDK (set JAVA_HOME) - the Forge layer needs its jni.h and its javac"
		exit 1
	fi
	say "no Java 8 JDK (set JAVA_HOME) - no Forge layer, so a .jar in mods/ is ignored. The main menu's"
	say "  Mods screen names the file and says so; see docs/manual ch. 19."
	none
fi

inc="-I$jh/include"
for d in "$jh/include"/*/; do
	if [ -d "$d" ]; then inc="$inc -I$d"; fi
done

# Which shim this checkout can build, and the stamp of the one that is wanted
kind=loader
if [ -f libraries/com/mojang/minecraft/1.12.2/minecraft-1.12.2-client.jar ] && [ -f tools/mcp/joined.srg ] &&
   [ -f tools/forge/forge-1.12.2-14.23.5.2860-universal.jar ] && [ -f tools/forge/forge-1.12.2-14.23.5.2860-sources.jar ]; then
	kind=full
fi
sum=`find java -type f -exec cksum {} + | LC_ALL=C sort | cksum`
stamp="$kind $sum"

if [ ! -f build/slopcraft-forge.jar ] || [ "`cat build/.forge-java 2>/dev/null`" != "$stamp" ]; then
	mkdir -p build
	rm -f build/.forge-java
	ok=1
	# -f and ROOT=., not -C java: -C is not in POSIX.1-2017 and a strict make rejects it (java/Makefile).
	if [ "$kind" = full ]; then
		say "JDK $jh - building the Java half of the Forge layer: the full shim and its test mods (a few minutes)"
		{ "$MAKE" -f java/Makefile ROOT=. full && "$MAKE" -f java/Makefile ROOT=. full-mods; } >&2 || ok=
	else
		say "JDK $jh - building the Java half of the Forge layer: the loader-only shim (the full one needs"
		say "  libraries/, tools/mcp and tools/forge: see java/Makefile)"
		"$MAKE" -f java/Makefile ROOT=. >&2 || ok=
	fi
	if [ -n "$ok" ] && [ -f build/slopcraft-forge.jar ]; then
		echo "$stamp" > build/.forge-java
	else
		rm -f build/slopcraft-forge.jar
		if [ "$mode" = yes ]; then
			say "FORGE=yes: the Java half of the Forge layer would not build (see above)"
			exit 1
		fi
		say "the Java half would not build - .jar mods will be ignored (docs/manual ch. 19)"
		none
	fi
fi

ld=`sh tools/gen/jvmlink.sh "$cc" "$exe"`
[ -z "$ld" ] || rm -f "$exe"
say "Forge layer: in, .jar mods load ($jh)"
echo "forge_obj='src/forge/forge_main.o src/forge/forge_jvm.o src/forge/forge_bridge.o src/forge/forge_ext.o'; forge_flags='-DFORGE $inc'; forge_ld='$ld'"
