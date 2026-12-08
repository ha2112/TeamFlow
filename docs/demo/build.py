"""Builds docs/demo/TeamFlow-progress-demo.pdf.

Fills {{client:FILE}} / {{all:FILE}} / {{from:MARK:FILE}} in slides.html with captures/FILE (run capture.sh first),
prints the slides with headless Chrome, and puts page 1 of the design deck in front as the cover.
"""
import html
import pathlib
import re
import subprocess
import sys

HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parent.parent
CHROME = "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome"
OUT = HERE / "TeamFlow-progress-demo.pdf"
BUILD = HERE / "build"


def capture(kind, name, start=None):
    text = (HERE / "captures" / name).read_text(encoding="utf-8")
    lines = text.splitlines()
    if start:
        # {{from:MARK:FILE}}: skip silent setup, start at the first line containing MARK.
        lines = lines[next(i for i, l in enumerate(lines) if start in l):]
    if kind == "client":
        # Drop the client's help text; keep printed frames and result lines.
        lines = [l for l in lines if l.startswith("[") or l.startswith("   ")]
    return html.escape("\n".join(lines))  # lines themselves are not changed


def main():
    BUILD.mkdir(exist_ok=True)
    source = (HERE / "slides.html").read_text(encoding="utf-8")
    filled = re.sub(r"\{\{(client|all):([\w.-]+)\}\}", lambda m: capture(m[1], m[2]), source)
    filled = re.sub(r"\{\{from:([^:}]+):([\w.-]+)\}\}", lambda m: capture("all", m[2], m[1]), filled)
    page = HERE / "slides.filled.html"  # next to assets/ so the background image resolves
    page.write_text(filled, encoding="utf-8")

    slides_pdf = BUILD / "slides.pdf"
    subprocess.run([CHROME, "--headless", "--disable-gpu", "--no-pdf-header-footer",
                    f"--print-to-pdf={slides_pdf}", page.as_uri()],
                   check=True, capture_output=True)
    page.unlink()

    cover = BUILD / "cover.pdf"
    subprocess.run(["pdfseparate", "-f", "1", "-l", "1", str(ROOT / "Network prog.pdf"), str(cover)], check=True)
    subprocess.run(["pdfunite", str(cover), str(slides_pdf), str(OUT)], check=True)
    print(OUT)


if __name__ == "__main__":
    sys.exit(main())
