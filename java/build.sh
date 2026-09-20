#!/bin/sh
# Builds the Java half of the optional Forge compatibility layer:
#   <build>/slopcraft-forge.jar   the Forge 1.12.2 API shim (net.minecraft.* members under their SRG names)
#   <build>/testmods/*.jar        the test mods in java/testmods, reobfuscated like release mods
# Usage: java/build.sh <build dir> [JAVA_HOME]
# Needs a JDK (javac, jar, java) >= 9 for --release 8; JDK 11 and 17 from OpenBSD ports work. The Makefile calls this
# when FORGE=1. MCP names are turned into SRG names by java/tools/Reobf.java, using tools/mcp when present and
# java/mappings/shim.map (the subset the shim needs, refreshed by each build that has tools/mcp) otherwise.
set -e
cd "$(dirname "$0")/.."
B=${1:-build}
JH=${2:-$JAVA_HOME}
if [ -z "$JH" ]; then
    for d in tools/jdk-*; do [ -x "$d/bin/javac" ] || [ -x "$d/bin/javac.exe" ] && JH=$d; done
fi
[ -n "$JH" ] || { echo "java/build.sh: no JDK (set JAVA_HOME)"; exit 1; }
JAVAC="$JH/bin/javac"; JAR="$JH/bin/jar"; JAVA="$JH/bin/java"
W="$B/java"
rm -rf "$W/mcp" "$W/srg" "$W/tools" "$W/tm"
mkdir -p "$W/mcp" "$W/srg" "$W/tools" "$W/tm" "$B/testmods"

echo "java: building the reobfuscator"
"$JAVAC" -nowarn -d "$W/tools" java/tools/Reobf.java

if [ -f tools/mcp/joined.srg ]; then MAP="--mcp tools/mcp"; EMIT="--emit-map java/mappings/shim.map"
else MAP="--map java/mappings/shim.map"; EMIT=""; fi

echo "java: compiling the Forge API shim"
find java/src -name '*.java' > "$W/sources.txt"
"$JAVAC" --release 8 -nowarn -encoding UTF-8 -d "$W/mcp" @"$W/sources.txt"
# resources shipped inside the shim (none are Mojang or Forge files)
if [ -d java/resources ]; then cp -r java/resources/. "$W/mcp/"; fi
"$JAVA" -cp "$W/tools" Reobf $MAP $EMIT --check --in "$W/mcp" --out "$W/srg" > "$W/reobf.log"
tail -n 1 "$W/reobf.log"
grep "unmapped" "$W/reobf.log" | head -n 40 || true
rm -f "$B/slopcraft-forge.jar"
"$JAR" cf "$B/slopcraft-forge.jar" -C "$W/srg" .
echo "java: built $B/slopcraft-forge.jar"

# test mods: each java/testmods/<name> has src/ (MCP-named sources) and optionally resources/
for m in java/testmods/*/; do
    [ -d "$m/src" ] || continue
    name=$(basename "$m")
    mkdir -p "$W/tm/$name/mcp" "$W/tm/$name/srg"
    find "$m/src" -name '*.java' > "$W/tm/$name/sources.txt"
    "$JAVAC" --release 8 -nowarn -encoding UTF-8 -cp "$W/mcp" -d "$W/tm/$name/mcp" @"$W/tm/$name/sources.txt"
    if [ -d "$m/resources" ]; then cp -r "$m/resources/." "$W/tm/$name/mcp/"; fi
    "$JAVA" -cp "$W/tools" Reobf $MAP --lib "$W/mcp" --in "$W/tm/$name/mcp" --out "$W/tm/$name/srg" > "$W/tm/$name/reobf.log"
    rm -f "$B/testmods/$name.jar"
    "$JAR" cf "$B/testmods/$name.jar" -C "$W/tm/$name/srg" .
    echo "java: built $B/testmods/$name.jar ($(tail -n 1 "$W/tm/$name/reobf.log"))"
done
