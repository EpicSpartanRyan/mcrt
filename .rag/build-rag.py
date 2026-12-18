#!/usr/bin/env python3
"""Build the mcrt docs RAG in Qdrant, Windows-native (no Docker).

Downloads a pinned Qdrant 1.20.2 Windows binary (sha256-verified),
starts it warm on http://localhost:6333, stages every source from
.rag/docs/sources.json (sparse clone at pinned ref, or fetch), chunks
and embeds with Ollama nomic-embed-text (768-dim) and upserts into the
`mcrt-docs` collection (hybrid BM25+RRF, int8 quantization — see
rag_search.py / rag-ingest.py).

State lives outside the repo: %USERPROFILE%\\.mcrt-rag (binary, venv,
logs, done-markers). Staged docs and Qdrant data live in the repo as
gitignored build output (.rag/docs/sources/, .rag/docs/qdrant/).

Usage:
    python .rag/build-rag.py [--resume] [--only <slug>] [--start-only]
Requires: git, uv, Ollama running on localhost:11434.
First run downloads Qdrant (~31 MB), all doc sources and, if missing,
the Ollama embedding model (~274 MB).
"""
import argparse, hashlib, html, json, os, shutil, ssl, subprocess, sys, tempfile, time, urllib.error, urllib.request, zipfile
from html.parser import HTMLParser
from pathlib import Path

QDRANT_VERSION = "1.20.2"
QDRANT_ZIP_URL = ("https://github.com/qdrant/qdrant/releases/download/"
                  "v1.20.2/qdrant-x86_64-pc-windows-msvc.zip")
QDRANT_ZIP_SHA256 = "7a5290b9ef1b204b250a1626ddafec580647ba3cc62ba1630b3a8efdc2718b32"
QDRANT_URL = os.environ.get("QDRANT_URL", "http://localhost:6333")
COLLECTION = "mcrt-docs"
OLLAMA_URL = os.environ.get("OLLAMA_URL", "http://localhost:11434")
OLLAMA_MODEL = "nomic-embed-text"
EMBED_DIMS = 768

SCRIPT_DIR = Path(__file__).resolve().parent
REPO_ROOT = SCRIPT_DIR.parent
SOURCES_JSON = SCRIPT_DIR / "docs" / "sources.json"
STAGE_DIR = REPO_ROOT / ".rag" / "docs" / "sources"
QDRANT_DATA = REPO_ROOT / ".rag" / "docs" / "qdrant"
RAG_DIR = Path(os.environ.get("RAG_DIR", Path.home() / ".mcrt-rag"))
QDRANT_BIN = RAG_DIR / "bin" / "qdrant.exe"
VENV_PY = RAG_DIR / "venv" / "Scripts" / "python.exe"
STATE_DIR, LOG_DIR = RAG_DIR / "state", RAG_DIR / "logs"
STAGE_EXTS = {".md": ".md", ".mdx": ".md", ".rst": ".txt", ".txt": ".txt",
              ".adoc": ".txt", ".h": ".txt", ".hpp": ".txt", ".json": ".txt"}

def log(msg):
    print(f"[{time.strftime('%H:%M:%S')}] {msg}", flush=True)

def http_ok(url, timeout=3):
    try:
        with urllib.request.urlopen(url, timeout=timeout) as r:
            return r.status < 400
    except Exception:
        return False

def install_qdrant():
    if QDRANT_BIN.exists():
        out = subprocess.run([str(QDRANT_BIN), "--version"], capture_output=True, text=True)
        if QDRANT_VERSION in out.stdout:
            log(f"qdrant {QDRANT_VERSION} already installed")
            return
    log(f"installing qdrant {QDRANT_VERSION} (Windows binary) ...")
    with tempfile.TemporaryDirectory() as tmp:
        zpath = Path(tmp) / "qdrant.zip"
        urllib.request.urlretrieve(QDRANT_ZIP_URL, zpath)
        digest = hashlib.sha256(zpath.read_bytes()).hexdigest()
        if digest != QDRANT_ZIP_SHA256:
            sys.exit(f"ERROR: sha256 mismatch for qdrant zip: {digest}")
        QDRANT_BIN.parent.mkdir(parents=True, exist_ok=True)
        with zipfile.ZipFile(zpath) as z:
            z.extract("qdrant.exe", QDRANT_BIN.parent)
    log("qdrant installed")

def ensure_qdrant():
    if http_ok(QDRANT_URL + "/readyz") or http_ok(QDRANT_URL + "/"):
        log(f"qdrant already listening at {QDRANT_URL}")
        return
    install_qdrant()
    QDRANT_DATA.mkdir(parents=True, exist_ok=True)
    LOG_DIR.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ, QDRANT__STORAGE__STORAGE_PATH=str(QDRANT_DATA))
    with open(LOG_DIR / "qdrant.log", "ab") as lf:
        proc = subprocess.Popen([str(QDRANT_BIN)], env=env, stdout=lf, stderr=lf,
                                creationflags=getattr(subprocess, "CREATE_NEW_PROCESS_GROUP", 0))
    (RAG_DIR / "qdrant.pid").write_text(str(proc.pid))
    for _ in range(60):
        if http_ok(QDRANT_URL + "/readyz"):
            log(f"qdrant up at {QDRANT_URL} (pid {proc.pid})")
            return
        time.sleep(1)
    sys.exit(f"ERROR: qdrant did not become ready (see {LOG_DIR / 'qdrant.log'})")

def ensure_python_deps():
    uv = shutil.which("uv")
    if not uv:
        sys.exit("ERROR: uv not found. Install it: winget install astral-sh.uv")
    if not VENV_PY.exists():
        subprocess.run([uv, "venv", str(RAG_DIR / "venv")], check=True)
    subprocess.run([uv, "pip", "install", "--python", str(VENV_PY),
                    "qdrant-client", "mcp"], check=True)

def ensure_ollama():
    if not http_ok(OLLAMA_URL + "/api/tags", timeout=5):
        sys.exit(f"ERROR: no Ollama at {OLLAMA_URL}. Start Ollama first.")
    with urllib.request.urlopen(OLLAMA_URL + "/api/tags", timeout=10) as r:
        tags = r.read().decode()
    if OLLAMA_MODEL in tags:
        log(f"ollama model {OLLAMA_MODEL} present")
        return
    log(f"pulling {OLLAMA_MODEL} (~274 MB) ...")
    req = urllib.request.Request(OLLAMA_URL + "/api/pull",
        data=json.dumps({"model": OLLAMA_MODEL, "stream": False}).encode(),
        headers={"Content-Type": "application/json"})
    with urllib.request.urlopen(req, timeout=900) as r:
        if b'"success"' not in r.read():
            sys.exit("ERROR: ollama pull failed")

def reset_collection():
    log(f"recreating collection {COLLECTION} (int8 quantization) ...")
    req = urllib.request.Request(f"{QDRANT_URL}/collections/{COLLECTION}", method="DELETE")
    try:
        urllib.request.urlopen(req, timeout=30).read()
    except Exception:
        pass
    body = json.dumps({"vectors": {"size": EMBED_DIMS, "distance": "Cosine"},
        "quantization_config": {"scalar": {"type": "int8", "quantile": 0.99,
                                           "always_ram": True}}}).encode()
    req = urllib.request.Request(f"{QDRANT_URL}/collections/{COLLECTION}",
        data=body, method="PUT", headers={"Content-Type": "application/json"})
    with urllib.request.urlopen(req, timeout=30) as r:
        if r.status != 200:
            sys.exit(f"ERROR: collection create HTTP {r.status}")
    subprocess.run([str(VENV_PY), str(SCRIPT_DIR / "ensure-bm25-index.py"),
                    "--collection", COLLECTION, "--qdrant-url", QDRANT_URL], check=True)

class TextExtractor(HTMLParser):
    def __init__(self):
        super().__init__(); self.out = []; self.skip = 0
    def handle_starttag(self, tag, attrs):
        if tag in ("script", "style", "noscript", "nav", "aside"):
            self.skip += 1
        elif not self.skip and tag in ("p", "div", "section", "article", "h1", "h2",
                "h3", "h4", "h5", "h6", "li", "tr", "pre", "br"):
            self.out.append("\n")
    def handle_endtag(self, tag):
        if tag in ("script", "style", "noscript", "nav", "aside"):
            self.skip = max(0, self.skip - 1)
        elif not self.skip and tag in ("p", "div", "section", "article", "h1", "h2",
                "h3", "h4", "h5", "h6", "li", "tr", "pre"):
            self.out.append("\n")
    def handle_data(self, d):
        if not self.skip:
            self.out.append(d)

def stage_clone(src, stage):
    with tempfile.TemporaryDirectory() as tmp:
        clone = Path(tmp) / "repo"
        subprocess.run(["git", "clone", "--filter=blob:none", "--no-checkout",
                        "--quiet", src["repo"], str(clone)], check=True)
        subprocess.run(["git", "-C", str(clone), "sparse-checkout", "set",
                        "--no-cone", *src["paths"]], check=True)
        subprocess.run(["git", "-C", str(clone), "checkout", "--quiet", src["ref"]],
                       check=True)
        count = 0
        for rel in src["paths"]:
            base = clone / rel
            files = [base] if base.is_file() else sorted(
                p for p in base.rglob("*") if p.is_file()) if base.exists() else []
            if not files:
                log(f"WARN: path {rel} not in clone (skipping)")
            for f in files:
                ext = STAGE_EXTS.get(f.suffix.lower())
                if not ext:
                    continue
                dest = stage / f.relative_to(clone)
                dest = dest.with_suffix(ext) if f.suffix.lower() != ext else dest
                if f.suffix.lower() in (".h", ".hpp", ".json"):
                    dest = stage / (str(f.relative_to(clone)) + ".txt")
                dest.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(f, dest)
                count += 1
        log(f"staged {count} files from clone")

def fetch_url(url):
    """GET url. Python's ssl module does not download missing intermediate
    certificates (AIA), so a server that sends an incomplete chain fails
    with CERTIFICATE_VERIFY_FAILED even though browsers accept it. On that
    error, retry with Windows' own curl.exe (Schannel), which verifies
    through the Windows certificate engine like the browser does.
    Verification stays on in both paths."""
    req = urllib.request.Request(url, headers={"User-Agent": "mcrt-rag/1.0"})
    try:
        with urllib.request.urlopen(req, timeout=120) as r:
            return r.read()
    except urllib.error.URLError as e:
        if not isinstance(getattr(e, "reason", None), ssl.SSLCertVerificationError):
            raise
        curl = shutil.which("curl")
        if not curl:
            raise
        log(f"python TLS verification failed ({e.reason.verify_message}); retrying with {curl}")
        out = subprocess.run([curl, "-fsSL", "--max-time", "120", "-A", "mcrt-rag/1.0", url],
                             capture_output=True)
        if out.returncode != 0:
            raise RuntimeError(f"curl failed too: {out.stderr.decode(errors='replace').strip()}")
        return out.stdout

def stage_fetches(src, stage):
    ok = 0
    for entry in src["fetches"]:
        log(f"fetch {entry['url']}")
        try:
            raw = fetch_url(entry["url"])
        except Exception as e:
            log(f"WARN: fetch failed ({e}), skipping")
            continue
        if entry["format"] == "html":
            parser = TextExtractor()
            parser.feed(raw.decode("utf-8", "replace"))
            text = html.unescape("".join(parser.out))
            lines = [" ".join(l.split()) for l in text.splitlines()]
            raw = "\n".join(l for l in lines if l).encode()
        if len(raw) < 1024:
            log("WARN: fetched page suspiciously small, skipping")
            continue
        (stage / entry["file"]).parent.mkdir(parents=True, exist_ok=True)
        (stage / entry["file"]).write_bytes(raw)
        ok += 1
    if not ok:
        raise RuntimeError("all fetches failed")

def run_source(src):
    slug, stage = src["slug"], STAGE_DIR / src["slug"]
    shutil.rmtree(stage, ignore_errors=True)
    stage.mkdir(parents=True)
    if src["kind"] in ("clone", "mixed"):
        stage_clone(src, stage)
    if src["kind"] in ("fetch", "fetch_md", "mixed"):
        stage_fetches(src, stage)
    if not any(stage.rglob("*")):
        raise RuntimeError("nothing staged")
    subprocess.run([str(VENV_PY), str(SCRIPT_DIR / "rag-ingest.py"),
                    "--source-dir", str(stage), "--source-slug", slug,
                    "--collection", COLLECTION, "--qdrant-url", QDRANT_URL,
                    "--embedder", "ollama", "--ollama-url", OLLAMA_URL,
                    "--ollama-model", OLLAMA_MODEL], check=True)

def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--resume", action="store_true")
    ap.add_argument("--only", metavar="SLUG")
    ap.add_argument("--start-only", action="store_true",
                    help="only ensure Qdrant is running")
    args = ap.parse_args()
    os.environ.setdefault("NO_PROXY", "localhost,127.0.0.1")
    RAG_DIR.mkdir(parents=True, exist_ok=True)
    STATE_DIR.mkdir(exist_ok=True)
    ensure_qdrant()
    if args.start_only:
        return 0
    ensure_python_deps()
    ensure_ollama()
    sources = json.loads(SOURCES_JSON.read_text(encoding="utf-8"))["sources"]
    if args.only:
        sources = [s for s in sources if s["slug"] == args.only]
        if not sources:
            sys.exit(f"ERROR: unknown slug {args.only}")
    elif not args.resume:
        reset_collection()
        for marker in STATE_DIR.glob("done-*"):
            marker.unlink()
    failed = []
    for src in sources:
        marker = STATE_DIR / f"done-{src['slug']}"
        if args.resume and marker.exists():
            log(f"[{src['slug']}] already done (skip)")
            continue
        log(f"=== [{src['slug']}] start ===")
        try:
            run_source(src)
            marker.touch()
            log(f"=== [{src['slug']}] done ===")
        except Exception as e:
            log(f"=== [{src['slug']}] FAILED: {e} ===")
            failed.append(src["slug"])
    if failed:
        log(f"FAILED sources: {', '.join(failed)}. The others are indexed and usable; "
            "retry only the failed ones with the 'RAG: Build (resume)' task (--resume)")
        return 1
    out = subprocess.run([str(VENV_PY), str(SCRIPT_DIR / "query-rag.py"),
                          "VK_KHR_ray_query acceleration structure",
                          "--collection", COLLECTION, "--qdrant-url", QDRANT_URL,
                          "--top", "3"], capture_output=True, text=True)
    print(out.stdout[-2000:])
    log("RAG build complete" if out.returncode == 0 else "verify query failed")
    return out.returncode

if __name__ == "__main__":
    raise SystemExit(main())
