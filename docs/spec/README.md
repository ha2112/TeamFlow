# TeamFlow — Formal Protocol Specification (LaTeX / Overleaf)

This directory contains the complete, modular LaTeX source for the TeamFlow Application Design & Exhaustive Wire Protocol Specification (`main.tex` + `chapters/01_*.tex` .. `11_*.tex`).

## How to Compile on Overleaf (Recommended)
1. Zip the contents of `docs/spec/` (so `main.tex` and `chapters/` are at the root of the archive):
   ```bash
   cd docs/spec && zip -r ../../TeamFlow-Protocol-Spec-Overleaf.zip main.tex chapters/
   ```
2. On [Overleaf](https://www.overleaf.com/), click **New Project → Upload Project** and select `TeamFlow-Protocol-Spec-Overleaf.zip`.
3. Keep the default **pdfLaTeX** compiler (TeX Live 2023/2024/2025) and click **Recompile**.
4. Download the generated A4 PDF for paper submission.

## Local Compilation (Optional)
If `pdflatex` (TeX Live) is installed locally:
```bash
cd docs/spec && pdflatex main.tex && pdflatex main.tex
```
