# TeamFlow — Formal Protocol Specification (LaTeX / PDF / Overleaf)

This directory contains the complete, modular LaTeX source (`main.tex` + `chapters/01_*.tex` .. `11_*.tex`) and compiled A4 PDF ([TeamFlow-Protocol-Spec.pdf](TeamFlow-Protocol-Spec.pdf)) for the TeamFlow Application Design & Exhaustive Wire Protocol Specification.

## Pre-Built PDF
- Ready-to-submit A4 PDF: [`TeamFlow-Protocol-Spec.pdf`](TeamFlow-Protocol-Spec.pdf) (compiled cleanly with TeX Live 2026 `pdflatex` via `latexmk`, 0 errors).

## Local & VS Code Compilation (LaTeX Workshop)
With TeX Live / TinyTeX installed locally (and the **LaTeX Workshop** extension in VS Code):
1. Open `docs/spec/main.tex` in VS Code and press `Ctrl+S` (auto-builds to `docs/spec/build/main.pdf`) and `Ctrl+Alt+V` to view side-by-side.
2. Or compile from the terminal:
   ```bash
   cd docs/spec
   latexmk -synctex=1 -interaction=nonstopmode -file-line-error -pdf -outdir=build main.tex
   cp build/main.pdf TeamFlow-Protocol-Spec.pdf
   ```

## Overleaf Compilation (Alternative)
1. Zip the contents of `docs/spec/` (so `main.tex` and `chapters/` are at the archive root):
   ```bash
   cd docs/spec && zip -r build/TeamFlow-Protocol-Spec-Overleaf.zip main.tex chapters/
   ```
2. On [Overleaf](https://www.overleaf.com/), click **New Project → Upload Project** and select `TeamFlow-Protocol-Spec-Overleaf.zip`.
3. Keep the default **pdfLaTeX** compiler and click **Recompile**.
