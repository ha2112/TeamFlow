# TeamFlow — Final Project Report (IT4062, SoICT, HUST)

This directory contains the LaTeX source (`main.tex`), HUST/SoICT cover asset (`assets/soict_logo.png`), and compiled A4 PDF ([TeamFlow-Report.pdf](TeamFlow-Report.pdf)) for the **TeamFlow Network Programming Project Report**.

## Pre-Built PDF
- Ready-to-submit A4 PDF: [`TeamFlow-Report.pdf`](TeamFlow-Report.pdf) (13 pages, concise visual-first 6-part walkthrough from Abstract through Build/Startup/DB, Protocol/Framing/TLS, Server Networking Core, Dedicated-Socket File Transfer, WebRTC Video Calls, Clients/Bridge/React UI, Verification & Live Trace, Conclusion, Team Contributions, and References; compiled with TeX Live 2026 `pdflatex`/`latexmk`, 0 errors, 0 warnings, 0 overfull hboxes).

## Compile in VS Code (LaTeX Workshop) or Terminal
1. In VS Code, open `docs/report/main.tex`, press `Ctrl+Alt+V` to open the live PDF tab side-by-side, and press `Ctrl+S` to recompile automatically into `docs/report/build/main.pdf`.
2. Or compile from the terminal:
   ```bash
   cd docs/report
   latexmk -synctex=1 -interaction=nonstopmode -file-line-error -pdf -outdir=build main.tex
   cp build/main.pdf TeamFlow-Report.pdf
   ```
