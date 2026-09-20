#!/bin/sh
# Builds the manual: docs/manual/manual.pdf (LaTeX's auxiliary files and logs go to docs/manual/build/)
cd "$(dirname "$0")" || exit 1
mkdir -p build
if command -v latexmk >/dev/null 2>&1; then
    exec latexmk -pdf -interaction=nonstopmode -halt-on-error -emulate-aux-dir -auxdir=build manual.tex
fi
pdflatex -interaction=nonstopmode -halt-on-error -output-directory=build manual.tex &&
pdflatex -interaction=nonstopmode -halt-on-error -output-directory=build manual.tex &&
cp build/manual.pdf manual.pdf
