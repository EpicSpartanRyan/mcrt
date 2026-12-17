#!/usr/bin/env python3
"""Read .rag/docs/sources.json — the single source of truth for the RAG.

build-rag.sh drives its source loop from this file; nothing about the
sources is hardcoded in the shell script. Usage:

    python3 .rag/rag_sources.py <sources.json> check
        Validate the registry (required fields, kinds, no spaces in
        values the shell splits on). Exit 0 when valid, 1 with the
        errors on stderr when not.

    python3 .rag/rag_sources.py <sources.json> list
        Print the source slugs, one per line, in registry order.

    python3 .rag/rag_sources.py <sources.json> show <slug>
        Print shell assignments for one source (repo, ref, sha, kind,
        paths, fetches) — `eval` them in build-rag.sh. Values contain
        no spaces or shell metacharacters (enforced by check), so the
        assignments are safe to eval.

Source kinds:
    clone    — git clone <repo> at <ref>, stage <paths> (dirs/files)
    fetch    — fetch_text each entry in <fetches> (HTML -> .txt)
    fetch_md — curl each URL in <fetches> as-is (raw text/Markdown)
    mixed    — clone <paths> AND fetch <fetches> into the same slug dir

Registry fields per source: slug, name, version (null for web-only
sources), repo, ref, sha (required for clone/mixed; optional
provenance for fetch kinds), kind, license, paths (clone/mixed),
fetches (fetch/fetch_md/mixed: [{url, file, format}]), note (optional).
A top-level "excluded" list documents deliberate omissions; the
validator ignores it.
"""

import json
import sys

REQUIRED = ("slug", "name", "kind", "license")
# repo/ref/sha are required for clone/mixed kinds; fetch kinds may
# carry them as provenance but web-only sources have no repo to pin.
PIN_REQUIRED_KINDS = ("clone", "mixed")
KINDS = ("clone", "fetch", "fetch_md", "mixed")
# Paths and fetch entries are split on spaces by the shell; forbid them.
FORBIDDEN = set(" \t\n\r\"'`$\\!*?[]{}()<>|&;")


def load(path):
    with open(path, encoding="utf-8") as f:
        return json.load(f)


def check(data):
    """Return a list of validation errors (empty when valid)."""
    errors = []
    sources = data.get("sources")
    if not isinstance(sources, list) or not sources:
        return ["registry has no non-empty 'sources' list"]
    seen = set()
    for i, s in enumerate(sources):
        where = f"sources[{i}] ({s.get('slug', '?')})"
        kind = s.get("kind")
        for field in REQUIRED:
            if field not in s or s[field] in (None, ""):
                errors.append(f"{where}: missing {field!r}")
        if kind in PIN_REQUIRED_KINDS:
            for field in ("repo", "ref", "sha"):
                if field not in s or s[field] in (None, ""):
                    errors.append(f"{where}: kind {kind!r} needs {field!r}")
        slug = s.get("slug", "")
        if slug in seen:
            errors.append(f"{where}: duplicate slug {slug!r}")
        seen.add(slug)
        if slug and any(c in FORBIDDEN for c in slug):
            errors.append(f"{where}: slug has shell-unsafe characters")
        name = s.get("name", "")
        if "'" in name:
            # show() single-quotes the name for eval; a quote would break it.
            errors.append(f"{where}: name must not contain single quotes")
        if kind not in KINDS:
            errors.append(f"{where}: unknown kind {kind!r}")
            continue
        if kind in ("clone", "mixed"):
            paths = s.get("paths")
            if not isinstance(paths, list) or not paths:
                errors.append(f"{where}: kind {kind!r} needs a non-empty 'paths' list")
            else:
                for p in paths:
                    if not isinstance(p, str) or not p or any(c in FORBIDDEN for c in p):
                        errors.append(f"{where}: bad path {p!r}")
        if kind in ("fetch", "fetch_md", "mixed"):
            fetches = s.get("fetches")
            if not isinstance(fetches, list) or not fetches:
                errors.append(f"{where}: kind {kind!r} needs a non-empty 'fetches' list")
            else:
                for f in fetches:
                    if not isinstance(f, dict):
                        errors.append(f"{where}: fetch entry is not an object: {f!r}")
                        continue
                    for field in ("url", "file", "format"):
                        if field not in f or not f[field]:
                            errors.append(f"{where}: fetch entry missing {field!r}: {f!r}")
                    url, file, fmt = f.get("url", ""), f.get("file", ""), f.get("format", "")
                    if any(c in FORBIDDEN for c in url + file + fmt):
                        errors.append(f"{where}: fetch entry has shell-unsafe characters: {f!r}")
                    if fmt not in ("html", "md"):
                        errors.append(f"{where}: fetch format must be 'html' or 'md': {f!r}")
                    if not url.startswith("https://"):
                        errors.append(f"{where}: fetch url must be https: {url!r}")
    return errors


def show(s):
    """Shell assignments for one source (values are eval-safe)."""
    paths = " ".join(s.get("paths") or [])
    fetches = " ".join(
        f"{f['url']}|{f['file']}|{f['format']}" for f in (s.get("fetches") or [])
    )
    lines = [
        f"SRC_NAME='{s['name']}'",
        f"SRC_REPO='{s.get('repo') or ''}'",
        f"SRC_REF='{s.get('ref') or ''}'",
        f"SRC_SHA='{s.get('sha') or ''}'",
        f"SRC_KIND='{s['kind']}'",
        f"SRC_PATHS='{paths}'",
        f"SRC_FETCHES='{fetches}'",
    ]
    return "\n".join(lines)


def main(argv):
    if len(argv) < 3:
        print(__doc__, file=sys.stderr)
        return 2
    data = load(argv[1])
    cmd = argv[2]
    if cmd == "check":
        errors = check(data)
        if errors:
            for e in errors:
                print(f"sources.json: {e}", file=sys.stderr)
            return 1
        print(f"sources.json OK: {len(data['sources'])} sources")
        return 0
    if cmd == "list":
        for s in data["sources"]:
            print(s["slug"])
        return 0
    if cmd == "show":
        if len(argv) < 4:
            print("show needs a slug", file=sys.stderr)
            return 2
        for s in data["sources"]:
            if s["slug"] == argv[3]:
                print(show(s))
                return 0
        print(f"no source with slug {argv[3]!r}", file=sys.stderr)
        return 1
    print(f"unknown command {cmd!r}", file=sys.stderr)
    return 2


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
