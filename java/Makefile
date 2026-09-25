# The Java half of SlopCraft's optional Forge compatibility layer.
#
# Strictly POSIX make, like the Makefile at the project root: no conditionals, no wildcards, no $(shell), no
# GNU-only functions, no pattern rules and no $^, so OpenBSD's make builds it as happily as GNU make does. POSIX
# make cannot find a JDK or choose the mappings itself - but a target's recipe is plain shell, so the recipes do
# both, the way the root Makefile's default target works out the front end. There is no configure step.
#
#   make -C java            build both products into build/ at the project root
#   make -C java forge      only the API shim
#   make -C java testmods   only the test mods (the shim is built first: they compile against its MCP-named classes)
#   make -C java shim       try to compile all of java/src - see "What is actually built" below
#   make -C java clean      remove the products and the working tree
#
# What it produces, under $(B) - a path relative to the project root, or an absolute one:
#
#   $(B)/slopcraft-forge.jar   the Forge 1.12.2 API shim (net.minecraft.* members under their SRG names)
#   $(B)/testmods/*.jar        the test mods in java/testmods, reobfuscated like release mods
#
#   make -C java B=/tmp/out              build somewhere other than build/
#   make -C java JAVA_HOME=/usr/local/jdk-17    use that JDK
#
# Needs a JDK (javac, jar, java) >= 9 for --release 8; JDK 11 and 17 from OpenBSD ports work. JAVA_HOME is used
# when it is set - in the environment or on the command line - and the bundled tools/jdk-* otherwise, which is
# what an unpacked tree on Windows has. This is not part of the client's build: the C client needs no JDK.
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

# The JDK, and the two paths every recipe needs afterwards: b, the product directory, and w, the working tree
# under it. JAVA_HOME is deliberately not given a default above: an undefined macro still expands to the
# environment variable of that name, so this honours a JAVA_HOME from the environment as the build script did,
# while make JAVA_HOME=... on the command line still wins.
JDK = jh='$(JAVA_HOME)'; \
	if [ -z "$$jh" ]; then \
	  for d in tools/jdk-*; do \
	    { [ -x "$$d/bin/javac" ] || [ -x "$$d/bin/javac.exe" ]; } && jh=$$d; \
	  done; \
	fi; \
	[ -n "$$jh" ] || { echo "java: no JDK (set JAVA_HOME)" >&2; exit 1; }; \
	JAVAC="$$jh/bin/javac"; JAR="$$jh/bin/jar"; JAVA="$$jh/bin/java"; \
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
	"$$JAVAC" --release 8 -nowarn -encoding UTF-8 -sourcepath java/src -d "$$w/mcp" $(ROOTS); \
	if [ -d java/resources ]; then cp -r java/resources/. "$$w/mcp/"; fi; \
	"$$JAVA" -cp "$$w/tools" Reobf $$map $$emit --check --in "$$w/mcp" --out "$$w/srg" > "$$w/reobf.log"; \
	tail -n 1 "$$w/reobf.log"; \
	grep "unmapped" "$$w/reobf.log" | head -n 40 || true; \
	rm -f "$$b/slopcraft-forge.jar"; \
	"$$JAR" cf "$$b/slopcraft-forge.jar" -C "$$w/srg" .; \
	echo "java: built $$b/slopcraft-forge.jar"

# The test mods: each java/testmods/<name> has src/ (MCP-named sources) and optionally resources/. They compile
# against the shim's MCP-named classes, which the forge target leaves in $(B)/java/mcp.
testmods: forge
	@set -e; cd '$(ROOT)'; $(JDK); $(MAPPINGS); \
	rm -rf "$$w/tm"; \
	mkdir -p "$$w/tm" "$$b/testmods"; \
	for m in java/testmods/*/; do \
	  [ -d "$$m/src" ] || continue; \
	  name=`basename "$$m"`; \
	  mkdir -p "$$w/tm/$$name/mcp" "$$w/tm/$$name/srg"; \
	  find "$$m/src" -name '*.java' > "$$w/tm/$$name/sources.txt"; \
	  "$$JAVAC" --release 8 -nowarn -encoding UTF-8 -cp "$$w/mcp" -d "$$w/tm/$$name/mcp" @"$$w/tm/$$name/sources.txt"; \
	  if [ -d "$$m/resources" ]; then cp -r "$$m/resources/." "$$w/tm/$$name/mcp/"; fi; \
	  "$$JAVA" -cp "$$w/tools" Reobf $$map --lib "$$w/mcp" --in "$$w/tm/$$name/mcp" --out "$$w/tm/$$name/srg" \
	    > "$$w/tm/$$name/reobf.log"; \
	  rm -f "$$b/testmods/$$name.jar"; \
	  "$$JAR" cf "$$b/testmods/$$name.jar" -C "$$w/tm/$$name/srg" .; \
	  count=`tail -n 1 "$$w/tm/$$name/reobf.log"`; \
	  echo "java: built $$b/testmods/$$name.jar ($$count)"; \
	done

# Everything in java/src, including the unfinished net.minecraft half. Expected to fail; the error count is the
# measure of how far the API shim still has to go. Never part of "all".
shim:
	@cd '$(ROOT)'; $(JDK); \
	mkdir -p "$$w/all"; \
	find java/src -name '*.java' > "$$w/all-sources.txt"; \
	"$$JAVAC" --release 8 -nowarn -encoding UTF-8 -Xmaxerrs 100000 -d "$$w/all" @"$$w/all-sources.txt" \
	  > "$$w/shim.log" 2>&1; \
	echo "java: full shim compile: `grep -c ' error:' \"$$w/shim.log\"` error(s), log in $$w/shim.log"; \
	grep -o 'package [a-zA-Z.]* does not exist' "$$w/shim.log" | sort -u

clean:
	@cd '$(ROOT)'; b='$(B)'; \
	rm -rf "$$b/java" "$$b/testmods"; \
	rm -f "$$b/slopcraft-forge.jar"

.PHONY: all forge testmods shim clean
