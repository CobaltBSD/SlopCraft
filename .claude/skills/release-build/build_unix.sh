#!/bin/sh
# build_unix.sh SRC.tar WORKDIR JDK_HOME OUT.tar.gz README NAME
#
# A release build of the client and the dedicated server on Linux or a BSD, with the libraries linked statically
# (STATIC_LIBS=yes), packed as OUT.tar.gz holding one directory NAME. Run it on the target system.
#
#   SRC.tar    the tree: git ls-files -z | tar --null -T - -cf SRC.tar
#   WORKDIR    a directory that does not exist yet; everything is built under it and nothing else is touched
#   OUT.tar.gz an absolute path, like the others
#   JDK_HOME   any JDK with include/jni.h and bin/javac (see below)
#   README     the text file to ship as README.txt
#
# The C half of the Forge layer needs only <jni.h>, which JNI keeps compatible from Java 8 on, so a stand-in
# JAVA_HOME exposes the given JDK's headers whatever its version. The Java half - the shim jar - is generated from
# Mojang's and Forge's jars and is never shipped, so an empty jar with the stamp the build expects keeps
# tools/gen/forge.sh from generating it here.
set -e
[ $# -eq 6 ] || { sed -n '2,5p' "$0"; exit 2; }
src=$1; w=$2; J=$3; out=$4; readme=$5; name=$6
[ ! -e "$w" ] || { echo "build_unix.sh: $w exists; give a directory that does not" >&2; exit 2; }
[ -f "$J/include/jni.h" ] || { echo "build_unix.sh: no $J/include/jni.h" >&2; exit 2; }
mkdir -p "$w/sc"
cd "$w/sc"
tar xf "$src"

S=$w/jdkshim
mkdir -p "$S/bin"
ln -s "$J/include" "$S/include"
printf '#!/bin/sh\nexec %s/bin/javac "$@"\n' "$J" > "$S/bin/javac"
chmod +x "$S/bin/javac"
mkdir -p build
sum=$(find java -type f -exec cksum {} + | LC_ALL=C sort | cksum)
echo "loader $sum" > build/.forge-java
: > build/slopcraft-forge.jar
JAVA_HOME=$S
export JAVA_HOME

make -j4 FORGE=yes STATIC_LIBS=yes > build/rel.log 2>&1 || { tail -30 build/rel.log; exit 1; }
cp build/slopcraft build/slopcraft.client
make STATIC_LIBS=yes server > build/rel_server.log 2>&1 || { tail -30 build/rel_server.log; exit 1; }
mv build/slopcraft.client build/slopcraft
echo "warnings: $(grep -c 'warning:' build/rel.log) client, $(grep -c 'warning:' build/rel_server.log) server"

d=$w/pkg/$name
mkdir -p "$d"
cp build/slopcraft build/slopcraft-server LICENSE NOTICE docs/slopcraft.6 "$d/"
strip "$d/slopcraft" "$d/slopcraft-server"
tr -d '\r' < "$readme" > "$d/README.txt"
( cd "$w/pkg" && tar czf "$out" "$name" )
ls -l "$out"
echo "the client needs from the system:"
ldd "$d/slopcraft" | awk '{ print "  " $1 }'
