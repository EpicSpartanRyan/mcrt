#!/usr/bin/env python3
"""Extract a PDF's text for the docs RAG (run under the RAG venv, needs pypdf).

    python .rag/pdf_to_text.py in.pdf out.txt --title "NVIDIA OptiX 9.1 programming guide"

Each page becomes a "## <title>, page N" section, so a query_docs hit says
which page it came from. The PDF text has no blank lines, and rag-ingest.py
cuts paragraphs longer than 2000 characters mid-word; so the lines of each
page are grouped into blocks of at most BLOCK_CHARS, split at line
boundaries and separated by blank lines. NFKC turns ligatures such as
U+FB01 "fi" back into plain letters so BM25 matches words like "configure".
Fails (exit 1) when the PDF has little or no text (a scan, or a broken file),
instead of staging an empty document.
"""
import argparse
import logging
import sys
import unicodedata

from pypdf import PdfReader

BLOCK_CHARS = 1500
MIN_CHARS_PER_PAGE = 200


def page_blocks(text):
    blocks, current = [], []
    size = 0
    for line in (l.strip() for l in text.splitlines()):
        if not line:
            continue
        if current and size + len(line) + 1 > BLOCK_CHARS:
            blocks.append("\n".join(current))
            current, size = [], 0
        current.append(line)
        size += len(line) + 1
    if current:
        blocks.append("\n".join(current))
    return blocks


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("pdf")
    ap.add_argument("out")
    ap.add_argument("--title", required=True)
    args = ap.parse_args()
    # pypdf warns once per font it cannot fully decode without fontTools;
    # the text it extracts is still right, the warnings only bury the log.
    logging.getLogger("pypdf").setLevel(logging.ERROR)

    reader = PdfReader(args.pdf)
    sections, total = [], 0
    for n, page in enumerate(reader.pages, 1):
        text = unicodedata.normalize("NFKC", page.extract_text() or "")
        blocks = page_blocks(text)
        total += sum(len(b) for b in blocks)
        if blocks:
            sections.append(f"## {args.title}, page {n}\n\n" + "\n\n".join(blocks))
    pages = len(reader.pages)
    if pages == 0 or total / pages < MIN_CHARS_PER_PAGE:
        print(f"ERROR: {args.pdf}: {total} characters of text in {pages} pages; "
              "not a text PDF (scanned or broken)", file=sys.stderr)
        return 1
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n\n".join(sections) + "\n")
    print(f"{pages} pages, {total} characters of text")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
