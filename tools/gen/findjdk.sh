#!/bin/sh
# findjdk.sh - prints the JDK the build uses, or nothing when there is none. Run from the project root.
#
# Shared by "make forge" (which needs the JDK's <jni.h>), java/Makefile (javac, jar, java) and tools/gen/forge.sh,
# so all three always agree. A JDK is only taken when its javac runs on this machine: a tree unpacked or copied from
# Windows carries Windows JDKs under tools/, whose bin/javac.exe cannot run on OpenBSD and whose include/win32/
# jni_md.h declares JNIEXPORT as __declspec(dllexport) - which clang rejects outside Windows ("__declspec
# attributes not enabled"). A JDK that runs here has the jni_md.h for here (include/openbsd, include/linux, ...).
#
# The order:
#   1. $JAVA_HOME, when it is set and usable (a warning when it is set but is not)
#   2. a bundled tools/jdk* - one of Java 9 or newer before a Java 8 one, and the last of each in name order
#   3. the usual system places: /usr/local/jdk-* (OpenBSD's packages), /usr/local/openjdk* (FreeBSD),
#      /usr/lib/jvm/* (Linux), /usr/pkg/java/openjdk* (NetBSD), /Library/Java/JavaVirtualMachines (macOS),
#      C:/Program Files/{Java,Eclipse Adoptium} (Windows) - again Java 9 or newer first
#   4. the javac on PATH, through the java.home its java reports
#
# Any Java from 8 up will do: java/Makefile compiles Java 8 class files whichever it is.

usable() {
	[ -n "$1" ] && [ -f "$1/include/jni.h" ] && "$1/bin/javac" -version > /dev/null 2>&1
}

if [ -n "$JAVA_HOME" ]; then
	if usable "$JAVA_HOME"; then echo "$JAVA_HOME"; exit 0; fi
	echo "findjdk: JAVA_HOME=$JAVA_HOME is not a JDK that runs here (no include/jni.h, or its bin/javac does not run): looking elsewhere" >&2
fi

# pick DIR...: the last usable JDK of Java 9 or newer among them, else the last usable Java 8 one
pick() {
	new=''; old=''
	for d in "$@"; do
		[ -d "$d" ] || continue
		usable "$d" || continue
		if [ -f "$d/lib/modules" ]; then new=$d; else old=$d; fi
	done
	if [ -n "$new" ]; then echo "$new"; elif [ -n "$old" ]; then echo "$old"; fi
}

jh=`pick tools/jdk*`
[ -n "$jh" ] || jh=`pick /usr/local/jdk-* /usr/local/openjdk* /usr/lib/jvm/* /usr/pkg/java/openjdk* \
	/Library/Java/JavaVirtualMachines/*/Contents/Home "C:/Program Files/Java"/* "C:/Program Files/Eclipse Adoptium"/*`
if [ -z "$jh" ] && command -v java > /dev/null 2>&1; then
	h=`java -XshowSettings:properties -version 2>&1 | sed -n 's/^ *java\.home = //p'`
	usable "$h" || h=`dirname "$h"`      # Java 8's java.home is the JDK's jre/
	usable "$h" && jh=$h
fi
[ -n "$jh" ] && echo "$jh"
exit 0
