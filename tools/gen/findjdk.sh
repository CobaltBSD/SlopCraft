#!/bin/sh
# findjdk.sh - prints the JDK the build uses, or nothing when there is none. Run from the project root.
#
# Shared by tools/gen/forge.sh, the Makefile's Forge layer probe (which needs the JDK's <jni.h>), and java/Makefile
# (javac, jar, java), so the two always agree. A JDK is only taken when its javac runs on this machine: a tree unpacked
# or copied from Windows carries Windows JDKs under tools/, whose bin/javac.exe cannot run on OpenBSD and whose
# include/win32/jni_md.h declares JNIEXPORT as __declspec(dllexport) - which clang rejects outside Windows ("__declspec
# attributes not enabled"). A JDK that runs here has the jni_md.h for here (include/openbsd, include/linux, ...).
#
# Java 8 is the only Java supported - Forge 1.12.2's own, and the one the client's Forge layer runs on - so only a
# Java 8 JDK is taken: one without the lib/modules image, which every JDK of Java 9 and newer has.
#
# The order:
#   1. $JAVA_HOME, when it is set and is a usable Java 8 JDK (a warning when it is set but is not)
#   2. a bundled tools/jdk* (tools/jdk8u504-b01), the last in name order
#   3. the usual system places: /usr/local/jdk-1.8.0 (OpenBSD's devel/jdk/1.8), /usr/local/openjdk8 (FreeBSD),
#      /usr/lib/jvm/java-8-* and java-1.8.0-* (Linux), /usr/pkg/java/openjdk8 (NetBSD),
#      /Library/Java/JavaVirtualMachines/*1.8* (macOS), C:/Program Files/{Java,Eclipse Adoptium}/jdk*8* (Windows)
#   4. the javac on PATH, through the java.home its java reports

usable() {
	[ -n "$1" ] && [ -f "$1/include/jni.h" ] && [ ! -f "$1/lib/modules" ] && "$1/bin/javac" -version > /dev/null 2>&1
}

if [ -n "$JAVA_HOME" ]; then
	if usable "$JAVA_HOME"; then echo "$JAVA_HOME"; exit 0; fi
	echo "findjdk: JAVA_HOME=$JAVA_HOME is not a Java 8 JDK that runs here (no include/jni.h, the lib/modules image of Java 9 and newer, or a bin/javac that does not run): looking elsewhere" >&2
fi

# pick DIR...: the last usable Java 8 JDK among them
pick() {
	found=''
	for d in "$@"; do
		[ -d "$d" ] || continue
		usable "$d" && found=$d
	done
	[ -n "$found" ] && echo "$found"
}

jh=`pick tools/jdk*`
[ -n "$jh" ] || jh=`pick /usr/local/jdk-1.8* /usr/local/openjdk8 /usr/lib/jvm/java-8-* /usr/lib/jvm/java-1.8.0-* \
	/usr/pkg/java/openjdk8 /Library/Java/JavaVirtualMachines/*1.8*/Contents/Home \
	"C:/Program Files/Java"/jdk*8* "C:/Program Files/Eclipse Adoptium"/jdk*8*`
if [ -z "$jh" ] && command -v java > /dev/null 2>&1; then
	h=`java -XshowSettings:properties -version 2>&1 | sed -n 's/^ *java\.home = //p'`
	usable "$h" || h=`dirname "$h"`      # Java 8's java.home is the JDK's jre/
	usable "$h" && jh=$h
fi
[ -n "$jh" ] && echo "$jh"
exit 0
