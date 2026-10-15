# The Java half of SlopCraft's optional Forge compatibility layer.
#
# Strictly POSIX make, like the Makefile at the project root: no conditionals, no wildcards, no $(shell), no
# GNU-only functions, no pattern rules and no $^, so OpenBSD's make builds it as happily as GNU make does. POSIX
# make cannot find a JDK or choose the mappings itself - but a target's recipe is plain shell, so the recipes do
# both, the way the root Makefile's default target works out the front end. There is no configure step.
#
#   cd java && make            build both products into build/ at the project root
#   cd java && make forge      only the API shim
#   cd java && make testmods   only the test mods (the shim is built first: they compile against its MCP-named classes)
#   cd java && make shim       try to compile all of java/src - see "What is actually built" below
#   cd java && make clean      remove the products and the working tree
#
# or, from the project root, make -f java/Makefile ROOT=. <target>, which is how the root Makefile and
# tools/gen/forge.sh run it. Not "make -C java": -C is not in POSIX.1-2017, and a strict make rejects it.
#
# What it produces, under $(B) - a path relative to the project root, or an absolute one:
#
#   $(B)/slopcraft-forge.jar   the Forge 1.12.2 API shim (net.minecraft.* members under their SRG names)
#   $(B)/testmods/*.jar        the test mods in java/testmods, reobfuscated like release mods
#
#   cd java && make B=/tmp/out                 build somewhere other than build/
#   cd java && make JAVA_HOME=/usr/local/jdk-17    use that JDK
#
# Needs a JDK (javac, jar, java) of Java 8 or newer: JDK 8, 11 and 17 from OpenBSD ports work, as do Temurin's.
# tools/gen/findjdk.sh chooses it: JAVA_HOME when it is set - in the environment or on the command line - and
# otherwise a bundled tools/jdk* (the last one of Java 9 or newer if there is one and a Java 8 one if not, which is
# what an unpacked tree on Windows has), then the system's (/usr/local/jdk-* on OpenBSD). Only a JDK whose javac
# runs on this machine is taken, so Windows JDKs carried along in a copied tree are passed over elsewhere. Whichever it is, what it compiles is Java 8 class files against Java 8's API (javac --release 8 on
# 9+, -source/-target 8 on 8), so the jars run on any Java from 8 up whatever built them. This is not part of the
# client's build: the C client needs no JDK.
#
# ---- What is actually built -------------------------------------------------------------------------------------
#
# java/src holds two things that are not at the same stage, and this Makefile does not pretend otherwise.
#
#   The FML half - mod discovery, ordering, construction, annotation injection, the event bus, the lifecycle - is
#   finished and is what "make forge" builds. It is built by naming a few roots and letting javac pull in
#   everything they reach through -sourcepath, so the jar is exactly the closed set of classes that compile and
#   nothing is listed by hand.
#
#   The net.minecraft half - Block, Item, World, Entity and the rest of the API a real mod calls - is a sketch.
#   Some 130 files of it exist, the hub classes they all need do not, and it has never compiled: "make shim" runs
#   javac over all of java/src so the size of the gap stays visible (it is about 2200 errors). It is not part of
#   "all" and nothing depends on it.
#
# MCP names are turned into SRG names by java/tools/Reobf.java, using tools/mcp when that is present and
# java/mappings/shim.map (the subset the shim needs, refreshed by each build that has tools/mcp) otherwise.
#
# Every recipe runs from the project root, so the paths in them are the project's own and $(B) is read there too.
# ROOT is where that root is, seen from this directory; override it to run this Makefile from somewhere else
# (make -f java/Makefile ROOT=. from the project root, say).

ROOT = ..
B = build

# The roots of the shim jar. javac follows every reference out of these through -sourcepath java/src, so this is a
# list of entry points, not a list of sources: Host is what the C side calls, and the rest are the API classes a
# mod jar names but that nothing inside the layer reaches on its own (annotations, mostly). Adding a class here
# adds it and its whole closure; a class whose closure does not compile stops the build, which is the point.
ROOTS = java/src/slopcraft/forge/Host.java \
	java/src/slopcraft/forge/Native.java \
	java/src/net/minecraftforge/fml/common/FMLLog.java \
	java/src/net/minecraftforge/fml/common/LoaderException.java \
	java/src/net/minecraftforge/fml/common/Optional.java \
	java/src/net/minecraftforge/fml/common/ProgressManager.java \
	java/src/net/minecraftforge/fml/common/ReflectionHelper.java \
	java/src/net/minecraftforge/fml/common/SidedProxy.java \
	java/src/net/minecraftforge/fml/common/event/FMLFingerprintViolationEvent.java \
	java/src/net/minecraftforge/fml/common/event/FMLModIdMappingEvent.java \
	java/src/net/minecraftforge/fml/common/eventhandler/IContextSetter.java \
	java/src/net/minecraftforge/fml/common/versioning/DefaultArtifactVersion.java \
	java/src/net/minecraftforge/fml/relauncher/IFMLLoadingPlugin.java \
	java/src/net/minecraftforge/fml/relauncher/ReflectionHelper.java \
	java/src/net/minecraftforge/fml/relauncher/SideOnly.java

# --- the two shell fragments the recipes share ----------------------------------------------------------------
# POSIX make has no conditionals and no functions, but a macro is plain text and a recipe is plain shell, so what
# the targets have in common is written once, here, and expanded into each of them.

# The JDK, and the paths every recipe needs afterwards: b, the product directory, and w, the working tree under it.
# JAVA_HOME is deliberately not given a default above: an undefined macro still expands to the environment variable
# of that name, so this honours a JAVA_HOME from the environment as the build script did, while make JAVA_HOME=...
# on the command line still wins. Then what differs between Java 8 and 9+ (a 9+ JDK has the lib/modules image):
#   rel   how javac makes Java 8 class files against Java 8's API: --release 8 on javac 9+; javac 8's class library
#         is Java 8's already, so -source/-target 8 there
#   ax    java's and javac's options for the build tools that use the JDK's own ASM (ShimGen, Transplant): on 9+ the
#         --add-exports of its packages; on 8, where nothing is encapsulated, none
#   axc   javac's options for them: the same on 9+; on 8 -XDignore.symbol.file, as javac 8 otherwise compiles against
#         ct.sym, which leaves jdk.internal out
#   tj    what ShimGen adds to its class path for javac's tree API (com.sun.source): lib/tools.jar on 8 only
#   t8    sources compiled with the tools on 8 only: java/tools/jdk8, the ClassRemapper Java 8's ASM 5.0 lacks
#   sep   the class path separator of the JDK that runs the recipes: ';' on Windows, ':' elsewhere
JDK = jh=`JAVA_HOME='$(JAVA_HOME)' sh tools/gen/findjdk.sh`; \
	[ -n "$$jh" ] || { echo "java: no JDK (set JAVA_HOME)" >&2; exit 1; }; \
	JAVAC="$$jh/bin/javac"; JAR="$$jh/bin/jar"; JAVA="$$jh/bin/java"; \
	case "`uname -s 2>/dev/null`" in MINGW*|MSYS*|CYGWIN*|Windows*) sep=';';; *) sep=':';; esac; \
	if [ -f "$$jh/lib/modules" ]; then rel='--release 8'; ax='$(ASM_EXPORTS)'; axc="$$ax"; tj=''; t8=''; \
	else rel='-source 8 -target 8'; ax=''; axc='-XDignore.symbol.file'; tj="$$sep$$jh/lib/tools.jar"; t8='java/tools/jdk8/*.java'; fi; \
	b='$(B)'; w="$$b/java"

# The mappings Reobf is given. A full MCP checkout in tools/mcp is authoritative and the shim's own subset is
# rewritten from it; without one, that subset is all there is.
MAPPINGS = if [ -f tools/mcp/joined.srg ]; then \
	  map='--mcp tools/mcp'; emit='--emit-map java/mappings/shim.map'; \
	else \
	  map='--map java/mappings/shim.map'; emit=''; \
	fi

# --- the targets ------------------------------------------------------------------------------------------------

all: forge testmods

forge:
	@set -e; cd '$(ROOT)'; $(JDK); $(MAPPINGS); \
	rm -rf "$$w/mcp" "$$w/srg" "$$w/tools"; \
	mkdir -p "$$w/mcp" "$$w/srg" "$$w/tools" java/mappings; \
	echo "java: building the reobfuscator"; \
	"$$JAVAC" -nowarn -d "$$w/tools" java/tools/Reobf.java; \
	echo "java: compiling the Forge API shim"; \
	"$$JAVAC" $$rel -nowarn -encoding UTF-8 -sourcepath java/src -d "$$w/mcp" $(ROOTS); \
	if [ -d java/resources ]; then cp -r java/resources/. "$$w/mcp/"; fi; \
	"$$JAVA" -cp "$$w/tools" Reobf $$map $$emit --check --in "$$w/mcp" --out "$$w/srg" > "$$w/reobf.log"; \
	tail -n 1 "$$w/reobf.log"; \
	grep "unmapped" "$$w/reobf.log" | head -n 40 || true; \
	rm -f "$$b/slopcraft-forge.jar" "$$b/slopcraft-forge.classpath"; \
	"$$JAR" cf "$$b/slopcraft-forge.jar" -C "$$w/srg" .; \
	echo "java: built $$b/slopcraft-forge.jar"

# The test mods: each java/testmods/<name> has src/ (MCP-named sources) and optionally resources/. They compile
# against the shim's MCP-named classes, which the forge target leaves in $(B)/java/mcp. A mod with a needs-full-shim
# file uses vanilla's classes, which only the full shim has: this target skips it and full-mods builds it.
testmods: forge
	@set -e; cd '$(ROOT)'; $(JDK); $(MAPPINGS); \
	rm -rf "$$w/tm"; \
	mkdir -p "$$w/tm" "$$b/testmods"; \
	for m in java/testmods/*/; do \
	  [ -d "$$m/src" ] || continue; \
	  name=`basename "$$m"`; \
	  if [ -f "$$m/needs-full-shim" ]; then echo "java: $$name needs the full shim (make -f java/Makefile ROOT=. full full-mods): skipped"; continue; fi; \
	  mkdir -p "$$w/tm/$$name/mcp" "$$w/tm/$$name/srg"; \
	  find "$$m/src" -name '*.java' > "$$w/tm/$$name/sources.txt"; \
	  "$$JAVAC" $$rel -nowarn -encoding UTF-8 -cp "$$w/mcp" -d "$$w/tm/$$name/mcp" @"$$w/tm/$$name/sources.txt"; \
	  if [ -d "$$m/resources" ]; then cp -r "$$m/resources/." "$$w/tm/$$name/mcp/"; fi; \
	  "$$JAVA" -cp "$$w/tools" Reobf $$map --lib "$$w/mcp" --in "$$w/tm/$$name/mcp" --out "$$w/tm/$$name/srg" \
	    > "$$w/tm/$$name/reobf.log"; \
	  rm -f "$$b/testmods/$$name.jar"; \
	  if [ -f "$$m/MANIFEST.MF" ]; then "$$JAR" cfm "$$b/testmods/$$name.jar" "$$m/MANIFEST.MF" -C "$$w/tm/$$name/srg" .; \
	  else "$$JAR" cf "$$b/testmods/$$name.jar" -C "$$w/tm/$$name/srg" .; fi; \
	  count=`tail -n 1 "$$w/tm/$$name/reobf.log"`; \
	  echo "java: built $$b/testmods/$$name.jar ($$count)"; \
	done

# Everything in java/src, including the unfinished net.minecraft half. Expected to fail; the error count is the
# measure of how far the API shim still has to go. Never part of "all".
shim:
	@cd '$(ROOT)'; $(JDK); \
	mkdir -p "$$w/all"; \
	find java/src -name '*.java' > "$$w/all-sources.txt"; \
	"$$JAVAC" $$rel -nowarn -encoding UTF-8 -Xmaxerrs 100000 -d "$$w/all" @"$$w/all-sources.txt" \
	  > "$$w/shim.log" 2>&1 || :; \
	echo "java: full shim compile: `grep -c ' error:' \"$$w/shim.log\"` error(s), log in $$w/shim.log"; \
	grep -o 'package [a-zA-Z.]* does not exist' "$$w/shim.log" | sort -u

clean:
	@cd '$(ROOT)'; b='$(B)'; \
	rm -rf "$$b/java" "$$b/testmods"; \
	rm -f "$$b/slopcraft-forge.jar"

# --- the full shim: the real classes, and the engine's --------------------------------------------------------
#
#   cd java && make full        build $(B)/slopcraft-forge.jar from the real Forge-patched vanilla and Forge classes
#   cd java && make full-mods   the test mods, compiled against it (the one to install is $(B)/testmods/coppercraft.jar)
#
# What "full" builds is the shim a real Forge mod runs on: java/tools/ShimGen.java reads the vanilla 1.12.2 client
# jar, applies Forge's binary patches, renames it to MCP and SRG names with the mappings in tools/mcp, and splits
# it - with Forge's own universal jar - into the classes that are pure logic, which go into the jar as their real
# bytecode (every block, item, registry, NBT, maths and Forge API class), and the classes whose state is the
# engine's, which are generated as source: every member there, the ones java/src and java/full wire to the engine
# written by hand, the rest reporting themselves when a mod reaches them. $(B)/java/coverage.txt counts both.
#
# It needs, besides the JDK:
#   libraries/        the vanilla client jar and its libraries, as the launcher lays them out (CLIENT_JAR, LIBS)
#   tools/mcp         the MCP mappings (joined.srg, fields.csv, methods.csv, params.csv)
#   tools/forge       Forge's universal and sources jars for 1.12.2 (FORGE_UNIVERSAL, FORGE_SOURCES)
#   PYTHON            a Python 3 with its lzma module, to unwrap Forge's binpatches.pack.lzma
#   UNPACK200         the pack200 unpacker, which JDKs up to 13 ship as bin/unpack200 (JDK 14 removed it). The
#                     recipe tries the build JDK's bin (a Java 8 JDK has one), then the PATH; any JDK 8-13's
#                     copy will do, the one inside another program's bundled Java runtime included. Only the
#                     binpatches step needs it, and only once: its output is kept in $(B)/forge/binpatches.jar.
#
# None of these are part of the project: the recipe checks for each and says which is missing.

FORGE_VERSION = 1.12.2-14.23.5.2860
FORGE_UNIVERSAL = tools/forge/forge-$(FORGE_VERSION)-universal.jar
FORGE_SOURCES = tools/forge/forge-$(FORGE_VERSION)-sources.jar
CLIENT_JAR = libraries/com/mojang/minecraft/1.12.2/minecraft-1.12.2-client.jar

# The client's libraries, as the 1.12.2 launcher profile names them (under libraries/). ShimGen reads them for the
# types vanilla's signatures name, javac compiles against them, and the game's class path is made of them.
LIBS = com/google/guava/guava/21.0/guava-21.0.jar com/google/code/gson/gson/2.8.0/gson-2.8.0.jar \
	io/netty/netty-all/4.1.9.Final/netty-all-4.1.9.Final.jar org/apache/logging/log4j/log4j-api/2.8.1/log4j-api-2.8.1.jar \
	org/apache/logging/log4j/log4j-core/2.8.1/log4j-core-2.8.1.jar org/apache/commons/commons-lang3/3.5/commons-lang3-3.5.jar \
	commons-io/commons-io/2.5/commons-io-2.5.jar commons-codec/commons-codec/1.10/commons-codec-1.10.jar \
	org/lwjgl/lwjgl/lwjgl/2.9.4-nightly-20150209/lwjgl-2.9.4-nightly-20150209.jar \
	org/lwjgl/lwjgl/lwjgl_util/2.9.4-nightly-20150209/lwjgl_util-2.9.4-nightly-20150209.jar \
	com/mojang/authlib/1.5.25/authlib-1.5.25.jar com/mojang/realms/1.10.22/realms-1.10.22.jar \
	it/unimi/dsi/fastutil/7.1.0/fastutil-7.1.0.jar net/sf/jopt-simple/jopt-simple/5.0.3/jopt-simple-5.0.3.jar \
	com/paulscode/soundsystem/20120107/soundsystem-20120107.jar com/ibm/icu/icu4j-core-mojang/51.2/icu4j-core-mojang-51.2.jar \
	org/apache/commons/commons-compress/1.8.1/commons-compress-1.8.1.jar org/apache/httpcomponents/httpclient/4.3.3/httpclient-4.3.3.jar \
	org/apache/httpcomponents/httpcore/4.3.2/httpcore-4.3.2.jar net/java/jinput/jinput/2.0.5/jinput-2.0.5.jar \
	com/mojang/text2speech/1.10.3/text2speech-1.10.3.jar oshi-project/oshi-core/1.1/oshi-core-1.1.jar \
	net/java/dev/jna/jna/4.4.0/jna-4.4.0.jar org/ow2/asm/asm/9.6/asm-9.6.jar java3d/vecmath/1.5.2/vecmath-1.5.2.jar

# The libraries Forge's installer adds to the game's class path, which mods use as Forge's own (CraftTweaker and Quark
# Trove's collections, a Scala mod Scala's library): put on the game's class path when they are in libraries/, as
# the launcher lays them out. Nothing in the shim needs them, so a missing one is not an error.
FORGE_LIBS = net/sf/trove4j/trove4j/3.0.3/trove4j-3.0.3.jar org/apache/maven/maven-artifact/3.5.3/maven-artifact-3.5.3.jar \
	lzma/lzma/0.0.1/lzma-0.0.1.jar com/typesafe/config/1.2.1/config-1.2.1.jar org/jline/jline/3.5.1/jline-3.5.1.jar \
	com/typesafe/akka/akka-actor_2.11/2.3.3/akka-actor_2.11-2.3.3.jar org/scala-lang/scala-library/2.11.1/scala-library-2.11.1.jar \
	org/scala-lang/scala-reflect/2.11.1/scala-reflect-2.11.1.jar org/scala-lang/scala-compiler/2.11.1/scala-compiler-2.11.1.jar \
	org/scala-lang/modules/scala-xml_2.11/1.0.2/scala-xml_2.11-1.0.2.jar \
	org/scala-lang/modules/scala-parser-combinators_2.11/1.0.1/scala-parser-combinators_2.11-1.0.1.jar

# ShimGen reaches into the JDK's own copy of ASM (jdk.internal.org.objectweb.asm), so on Java 9 and newer the tool
# is compiled and run with the packages it needs exported to it (the JDK fragment's ax; Java 8 has no modules).
ASM_EXPORTS = --add-exports java.base/jdk.internal.org.objectweb.asm=ALL-UNNAMED \
	--add-exports java.base/jdk.internal.org.objectweb.asm.tree=ALL-UNNAMED \
	--add-exports java.base/jdk.internal.org.objectweb.asm.commons=ALL-UNNAMED \
	--add-exports java.base/jdk.internal.org.objectweb.asm.signature=ALL-UNNAMED

# ASM's tree, commons, util and signature packages for coremods (java/tools/AsmFromJdk.java): the class path has
# ASM's core only, and the JDK carries the rest - in java.base from Java 9 on, in rt.jar on Java 8, whose ASM lacks
# ClassRemapper (java/tools/jdk8 is compiled and added), and older than Mixin needs, so a JDK 9+ under tools/ is read
# instead when there is one. Java 8 class files whichever JDK runs it.
asm-extras:
	@set -e; cd '$(ROOT)'; $(JDK); \
	rm -rf "$$w/asmtool"; mkdir -p "$$w/asmtool"; \
	"$$JAVAC" $$axc -nowarn -d "$$w/asmtool" java/tools/AsmFromJdk.java $$t8; \
	"$$JAVA" -cp "$$w/asmtool" AsmFromJdk "$$w/asm-extras.jar" --also "$$w/asmtool" --search tools

# The jar and class path file of an earlier build are removed first: the loader-only jar carries small stand-ins
# for guava, gson, log4j and netty, and a client that found it beside a class path naming the real libraries -
# or found it still there after a full build that stopped part way - ran the stand-ins in front of the real
# jars (java.lang.NoSuchMethodError: ...ImmutableList.sortedCopyOf). The loader-only build removes the class
# path file for the same reason. No jar at all is a clear message from the client; a mismatched one is not.
full: binpatches asm-extras
	@set -e; cd '$(ROOT)'; $(JDK); \
	rm -f "$$b/slopcraft-forge.jar" "$$b/slopcraft-forge.classpath"; \
	for f in '$(CLIENT_JAR)' '$(FORGE_UNIVERSAL)' '$(FORGE_SOURCES)' tools/mcp/joined.srg; do \
	  [ -f "$$f" ] || { echo "java: $$f is missing (see the notes above the full target)" >&2; exit 1; }; \
	done; \
	libs=''; for j in $(LIBS); do \
	  [ -f "libraries/$$j" ] || { echo "java: libraries/$$j is missing" >&2; exit 1; }; \
	  libs="$$libs --lib libraries/$$j"; \
	done; \
	rm -rf "$$w/gentool"; mkdir -p "$$w/gentool" "$$w/tools"; \
	echo "java: building the generator"; \
	"$$JAVAC" $$axc -nowarn -cp "$$w/gentool$$tj" -d "$$w/gentool" java/tools/ShimGen.java $$t8; \
	"$$JAVAC" -nowarn -d "$$w/tools" java/tools/Reobf.java; \
	"$$JAVAC" $$axc -nowarn -cp "$$w/gentool" -d "$$w/gentool" java/tools/Transplant.java; \
	rm -rf "$$w/gen" "$$w/real-mcp" "$$w/real-srg" "$$w/engine-real-mcp" "$$w/genout" "$$w/genout-srg" "$$w/vanilla-srg" "$$w/jar"; \
	echo "java: generating the shim (vanilla patched by Forge, split into real classes and the engine's)"; \
	"$$JAVA" $$ax -Xmx3g -cp "$$w/gentool$$tj" ShimGen --client '$(CLIENT_JAR)' --binpatches "$$b/forge/binpatches.jar" \
	  --mcp tools/mcp --forge '$(FORGE_UNIVERSAL)' --forge-src '$(FORGE_SOURCES)' --hand java/src --overlay java/full \
	  --out "$$w/gen" --real-mcp "$$w/real-mcp" --real-srg "$$w/real-srg" --report "$$w/coverage.txt" $$libs --lib "$$w/asm-extras.jar"; \
	echo "java: compiling the engine's classes against the real ones"; \
	cp="$$w/real-mcp"; for j in "$$w"/libs-compile/*.jar; do cp="$$cp$$sep$$j"; done; \
	find "$$w/gen" -name '*.java' > "$$w/gen-sources.txt"; \
	mkdir -p "$$w/genout"; \
	"$$JAVAC" $$rel -nowarn -encoding UTF-8 -proc:none -Xmaxerrs 100000 -cp "$$cp" -d "$$w/genout" @"$$w/gen-sources.txt" \
	  > "$$w/gen-compile.log" 2>&1 || { grep -A3 ' error:' "$$w/gen-compile.log" | head -n 60; exit 1; }; \
	"$$JAVA" $$ax -cp "$$w/gentool" Transplant --gen "$$w/genout" --real "$$w/engine-real-mcp" \
	  --members "$$w/gen-members.txt" --classes java/tools/transplant-classes.txt --deny java/tools/transplant-deny.txt \
	  --report "$$w/transplant.txt"; \
	"$$JAVA" -cp "$$w/tools" Reobf --mcp tools/mcp --lib "$$w/real-mcp" --in "$$w/genout" --out "$$w/genout-srg" > "$$w/reobf-full.log"; \
	tail -n 1 "$$w/reobf-full.log"; \
	"$$JAVA" -cp "$$w/tools" Reobf --mcp tools/mcp --lib "$$w/real-mcp" --in "$$w/engine-real-mcp" --out "$$w/vanilla-srg" > "$$w/reobf-vanilla.log"; \
	mkdir -p "$$w/jar/slopcraft/forge"; \
	cp -r "$$w/real-srg/." "$$w/jar/"; \
	cp -r "$$w/genout-srg/." "$$w/jar/"; \
	cp -r "$$w/override-srg/." "$$w/jar/"; \
	cp "$$w/gen/slopcraft/forge/stubs.txt" "$$w/jar/slopcraft/forge/stubs.txt"; \
	here=`pwd`; case "$$JAR" in /*|?:*) aj="$$JAR";; *) aj="$$here/$$JAR";; esac; \
	case '$(FORGE_UNIVERSAL)' in /*|?:*) fu='$(FORGE_UNIVERSAL)';; *) fu="$$here/$(FORGE_UNIVERSAL)";; esac; \
	(cd "$$w/jar" && "$$aj" xf "$$fu" assets/fml/textures/gui/forge.png); \
	mkdir -p "$$w/jar/sc_vanilla"; cp -r "$$w/vanilla-srg/." "$$w/jar/sc_vanilla/"; \
	sed -n 's/^CL: //p' tools/mcp/joined.srg > "$$w/jar/slopcraft/forge/notch-classes.txt"; \
	grep -E '^(CL|FD|MD): ' tools/mcp/joined.srg > "$$w/jar/slopcraft/forge/notch.srg"; \
	rm -f "$$b/slopcraft-forge.jar"; \
	"$$JAR" cf "$$b/slopcraft-forge.jar" -C "$$w/jar" .; \
	{ echo "$$w/vanilla-resources.jar"; echo "$$w/asm-extras.jar"; for j in $(LIBS); do echo "libraries/$$j"; done; \
	  for j in $(FORGE_LIBS); do [ ! -f "libraries/$$j" ] || echo "libraries/$$j"; done; } > "$$b/slopcraft-forge.classpath"; \
	head -n 4 "$$w/coverage.txt"; \
	echo "java: built $$b/slopcraft-forge.jar and its class path, $$b/slopcraft-forge.classpath"

# Forge's patches to vanilla: binpatches.pack.lzma in the universal jar is a pack200 archive inside an LZMA
# ("alone" format) stream. Unwrapped once; ShimGen reads the jar.
binpatches:
	@set -e; cd '$(ROOT)'; $(JDK); \
	[ -f "$$b/forge/binpatches.jar" ] && exit 0; \
	[ -f '$(FORGE_UNIVERSAL)' ] || { echo "java: $(FORGE_UNIVERSAL) is missing" >&2; exit 1; }; \
	py='$(PYTHON)'; [ -n "$$py" ] || for p in python3 python; do command -v $$p >/dev/null 2>&1 && { py=$$p; break; }; done; \
	[ -n "$$py" ] || { echo "java: no Python 3 (set PYTHON)" >&2; exit 1; }; \
	up='$(UNPACK200)'; \
	[ -n "$$up" ] || for c in "$$jh/bin/unpack200" "$$jh/bin/unpack200.exe" `command -v unpack200 2>/dev/null`; do [ -x "$$c" ] && { up=$$c; break; }; done; \
	[ -n "$$up" ] || { echo "java: no unpack200 (JDK 8-13 have one; set UNPACK200)" >&2; exit 1; }; \
	mkdir -p "$$b/forge"; \
	"$$py" -c "import lzma, sys, zipfile; open(sys.argv[2], 'wb').write(lzma.decompress(zipfile.ZipFile(sys.argv[1]).read('binpatches.pack.lzma'), format=lzma.FORMAT_ALONE))" \
	  '$(FORGE_UNIVERSAL)' "$$b/forge/binpatches.pack"; \
	"$$up" "$$b/forge/binpatches.pack" "$$b/forge/binpatches.jar"; \
	echo "java: unwrapped Forge's binary patches into $$b/forge/binpatches.jar"

# The test mods against the full shim: the MCP-named copy of the real classes and the compiled engine classes.
# Run it after full, never beside it in one make with -j: full deletes and rewrites what this compiles against
# (the top Makefile's forge target runs the two as separate makes).
full-mods:
	@set -e; cd '$(ROOT)'; $(JDK); \
	[ -d "$$w/genout" ] || { echo "java: build the full shim first (make -f java/Makefile ROOT=. full)" >&2; exit 1; }; \
	cp="$$w/real-mcp$$sep$$w/genout"; for j in "$$w"/libs-compile/*.jar; do cp="$$cp$$sep$$j"; done; \
	rm -rf "$$w/tmf"; mkdir -p "$$w/tmf" "$$b/testmods"; \
	for m in java/testmods/*/; do \
	  [ -d "$$m/src" ] || continue; \
	  name=`basename "$$m"`; \
	  mkdir -p "$$w/tmf/$$name/mcp"; \
	  find "$$m/src" -name '*.java' > "$$w/tmf/$$name/sources.txt"; \
	  "$$JAVAC" $$rel -nowarn -encoding UTF-8 -proc:none -cp "$$cp" -d "$$w/tmf/$$name/mcp" @"$$w/tmf/$$name/sources.txt"; \
	  if [ -d "$$m/resources" ]; then cp -r "$$m/resources/." "$$w/tmf/$$name/mcp/"; fi; \
	  "$$JAVA" -cp "$$w/tools" Reobf --mcp tools/mcp --lib "$$w/real-mcp" --lib "$$w/genout" \
	    --in "$$w/tmf/$$name/mcp" --out "$$w/tmf/$$name/srg" > "$$w/tmf/$$name/reobf.log"; \
	  rm -f "$$b/testmods/$$name.jar"; \
	  if [ -f "$$m/MANIFEST.MF" ]; then "$$JAR" cfm "$$b/testmods/$$name.jar" "$$m/MANIFEST.MF" -C "$$w/tmf/$$name/srg" .; \
	  else "$$JAR" cf "$$b/testmods/$$name.jar" -C "$$w/tmf/$$name/srg" .; fi; \
	  echo "java: built $$b/testmods/$$name.jar (`tail -n 1 \"$$w/tmf/$$name/reobf.log\"`)"; \
	done

.PHONY: all forge testmods shim clean full binpatches asm-extras full-mods
