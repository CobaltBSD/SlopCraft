# The SlopCraft manual: docs/manual/manual.pdf.
#
# Strictly POSIX make, like the Makefile at the project root: no conditionals, no wildcards, no $(shell), no
# GNU-only functions, no pattern rules and no $^, so OpenBSD's make builds it as happily as GNU make does. POSIX
# make cannot pick the LaTeX driver itself - but a target's recipe is plain shell, so the recipe looks for latexmk
# and falls back to running pdflatex twice, and the tables' recipe looks for a Python the same way.
#
#   make                 build manual.pdf; this is what the root Makefile's "docs" target runs
#   make docs            the same from the project root (not make -C docs/manual: -C is not POSIX.1-2017)
#   make clean           remove manual.pdf, the generated tables and LaTeX's auxiliary files
#
# LaTeX's auxiliary files and logs go to docs/manual/build/; only the finished PDF lands beside manual.tex. A TeX
# installation is needed (TeX Live or MiKTeX); the root Makefile's "docs" target adds a per-user Windows TeX Live
# to PATH before running this. Neither is needed to build the client, which is why the manual is not part of the
# client's default target.
#
#   make PDFLATEX=lualatex    build with another engine (used for both passes of the fallback)
#   make LATEXMK=             skip latexmk and always run PDFLATEX twice
#
# The ch/gen-*.tex tables are generated from the parity reports in docs/parity by tools/gen/parity_to_tex.py, so
# building the manual needs Python 3 (its standard library only) as well as TeX:
#
#   make PYTHON=python3.12    the interpreter to run it with (default: python3, else python)
#
# The tables are not kept in the repository; "make clean" removes them with the rest. Add a new chapter to
# CHAPTERS when you add one and a new report to PARITY: POSIX make has no wildcards to find them.

BUILDDIR = build
LATEXMK = latexmk
PDFLATEX = pdflatex
LATEXMKFLAGS = -pdf -interaction=nonstopmode -halt-on-error -emulate-aux-dir
PDFLATEXFLAGS = -interaction=nonstopmode -halt-on-error

CHAPTERS = \
	ch/01-introduction.tex \
	ch/02-building.tex \
	ch/03-running.tex \
	ch/04-architecture.tex \
	ch/05-formats.tex \
	ch/06-world.tex \
	ch/07-blocks.tex \
	ch/08-items.tex \
	ch/09-entities.tex \
	ch/10-worldgen.tex \
	ch/11-rendering.tex \
	ch/12-gui.tex \
	ch/13-sound.tex \
	ch/14-commands.tex \
	ch/15-network.tex \
	ch/16-performance.tex \
	ch/16-ultrafps.tex \
	ch/17-testing.tex \
	ch/18-differences.tex \
	ch/19-modding.tex \
	ch/19-modding-fluids.tex \
	ch/19-modding-structures.tex \
	ch/19-forge.tex \
	ch/A1-files.tex

GEN = \
	ch/gen-blocks.tex \
	ch/gen-commands.tex \
	ch/gen-entities.tex \
	ch/gen-gui.tex \
	ch/gen-items.tex \
	ch/gen-modding.tex \
	ch/gen-network.tex \
	ch/gen-rendering.tex \
	ch/gen-sound.tex \
	ch/gen-summary.tex \
	ch/gen-ultrafps.tex \
	ch/gen-worldgen.tex

PARITY = \
	../parity/blocks.md \
	../parity/commands.md \
	../parity/entities.md \
	../parity/gui.md \
	../parity/items.md \
	../parity/modding.md \
	../parity/network.md \
	../parity/rendering.md \
	../parity/sound.md \
	../parity/ultrafps.md \
	../parity/worldgen.md

PYTHON =

all: manual.pdf

# parity_to_tex.py writes every table at once, so they hang off one stamp in BUILDDIR.
$(GEN): $(BUILDDIR)/gen.stamp

$(BUILDDIR)/gen.stamp: $(PARITY) ../../tools/gen/parity_to_tex.py
	@py='$(PYTHON)'; \
	if [ -z "$$py" ]; then \
	  for p in python3 python; do \
	    if command -v $$p >/dev/null 2>&1 && $$p -c 'import sys; sys.exit(sys.version_info[0] < 3)' 2>/dev/null; then \
	      py=$$p; break; \
	    fi; \
	  done; \
	fi; \
	[ -n "$$py" ] || { echo "make: the manual's ch/gen-*.tex tables need Python 3 on PATH (PYTHON=)" >&2; exit 1; }; \
	mkdir -p $(BUILDDIR) && (cd ../.. && "$$py" tools/gen/parity_to_tex.py >/dev/null) && touch $(BUILDDIR)/gen.stamp

# latexmk runs the engine as often as the cross-references need and keeps its own files in BUILDDIR, leaving the
# PDF beside manual.tex; the fallback runs the engine twice (once to write the .aux, once to resolve it) and
# copies the PDF out of BUILDDIR itself.
manual.pdf: manual.tex $(CHAPTERS) $(GEN)
	@mkdir -p $(BUILDDIR)
	@if [ -n '$(LATEXMK)' ] && command -v '$(LATEXMK)' >/dev/null 2>&1; then \
	  '$(LATEXMK)' $(LATEXMKFLAGS) -auxdir=$(BUILDDIR) manual.tex; \
	else \
	  echo "make: no $(LATEXMK) on PATH, running $(PDFLATEX) twice" >&2; \
	  '$(PDFLATEX)' $(PDFLATEXFLAGS) -output-directory=$(BUILDDIR) manual.tex && \
	  '$(PDFLATEX)' $(PDFLATEXFLAGS) -output-directory=$(BUILDDIR) manual.tex && \
	  cp $(BUILDDIR)/manual.pdf manual.pdf; \
	fi

clean:
	rm -rf $(BUILDDIR)
	rm -f manual.pdf $(GEN)

# Nothing here is built by an inference rule, and some makes ship a built-in .tex one.
.SUFFIXES:

.PHONY: all clean
