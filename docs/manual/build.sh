#!/bin/sh
# Builds the manual: docs/manual/manual.pdf
cd "$(dirname "$0")" || exit 1
if command -v latexmk >/dev/null 2>&1; then
    exec latexmk -pdf -interaction=nonstopmode -halt-on-error manual.tex
fi
pdflatex -interaction=nonstopmode -halt-on-error manual.tex &&
pdflatex -interaction=nonstopmode -halt-on-error manual.tex
