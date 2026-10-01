#!/bin/sh
# forge.sh - "is the optional Forge compatibility layer buildable here?", for the Makefile's FORGE_PROBE.
#
# Run from the project root with the make command as the only argument. It prints two shell assignments on
# stdout for the Makefile to read back -
#
#	forge_obj='src/forge/forge_main.o src/forge/forge_jvm.o src/forge/forge_bridge.o src/forge/forge_ext.o'
#	forge_flags='-DFORGE -I<jdk>/include -I<jdk>/include/win32'
#
# - both empty when the layer cannot be built, and says which it was on stderr. Nothing else is printed on
# stdout, because the caller reads all of it.
#
# WHY THIS IS A FILE AND NOT A MACRO. Everything else the build probes for is a shell fragment inside the
# Makefile, and this was too, until the windows target's recipe - one string, REQUIRE and MODE and this and the
# front end all expanded into it - went past 8 kB, which is where the make bundled with the Windows toolchain
# truncates a recipe and the shell then reports "unexpected end of file". See the note above MODE in the
# Makefile. Four lines there and the rest here is what keeps that recipe inside the limit.
#
# WHAT IT LOOKS FOR. A JDK, because the layer costs a JDK twice: src/forge/*.c include <jni.h>, and the Java
# half (build/slopcraft-forge.jar, the shim mods are loaded against) is compiled by javac - forge_boot will not
# start without it. JAVA_HOME first, then a bundled tools/jdk* (Java 9 or newer before Java 8; any Java from 8 up
# will do), the same choice as "make forge" and java/Makefile. Every directory under include/ goes on the include
# path, which is how the per-system jni_md.h (include/win32, include/linux, include/openbsd) is found without
# naming the system.
#
# The Java half is built only when build/slopcraft-forge.jar is not there yet: it takes about ten seconds and
# nothing in an ordinary edit-build-run cycle invalidates it. "make forge" rebuilds it every time, and is the
# thing to run after changing anything under java/.
set -e
MAKE=${1:-make}

say() { echo "make: $*" >&2; }

jh=$JAVA_HOME
if [ -z "$jh" ]; then
	for d in tools/jdk*; do
		if [ -f "$d/include/jni.h" ] && { [ -z "$jh" ] || [ -f "$d/lib/modules" ]; }; then jh=$d; fi
	done
fi

if [ ! -f "$jh/include/jni.h" ]; then
	say "no JDK (set JAVA_HOME) - no Forge layer, so a .jar in mods/ is ignored. The main menu's"
	say "  Mods screen names the file and says so; see docs/manual ch. 19."
	echo "forge_obj=''; forge_flags=''"
	exit 0
fi

inc="-I$jh/include"
for d in "$jh/include"/*/; do
	if [ -d "$d" ]; then inc="$inc -I$d"; fi
done

if [ ! -f build/slopcraft-forge.jar ]; then
	say "JDK $jh - building the Java half of the Forge layer"
	# -f and ROOT=., not -C java: -C is not in POSIX.1-2017 and a strict make rejects it (java/Makefile).
	"$MAKE" -f java/Makefile ROOT=. >&2 || rm -f build/slopcraft-forge.jar
fi

if [ ! -f build/slopcraft-forge.jar ]; then
	say "the Java half would not build - .jar mods will be ignored (docs/manual ch. 19)"
	echo "forge_obj=''; forge_flags=''"
	exit 0
fi

say "Forge layer: in, .jar mods load ($jh)"
echo "forge_obj='src/forge/forge_main.o src/forge/forge_jvm.o src/forge/forge_bridge.o src/forge/forge_ext.o'; forge_flags='-DFORGE $inc'"
