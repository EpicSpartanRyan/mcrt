"""Start the docs RAG's Qdrant when it is not running (stdlib only).

Shared by .rag/build-rag.py (system Python, "RAG: Build" and
"RAG: Start Qdrant" tasks) and .rag/query-rag-mcp.py (RAG venv Python,
the docs-rag MCP server), so after a reboot the first query_docs call
starts Qdrant instead of failing with "connection refused".

Qdrant is started only if nothing answers at QDRANT_URL, only for a
localhost URL, and only one process at a time starts it (a lock file in
RAG_DIR; Cline and Claude Code each run their own docs-rag server).
"""
import contextlib
import hashlib
import os
import subprocess
import tempfile
import time
import urllib.parse
import urllib.request
import zipfile
from pathlib import Path

QDRANT_VERSION = "1.20.2"
QDRANT_ZIP_URL = ("https://github.com/qdrant/qdrant/releases/download/"
                  "v1.20.2/qdrant-x86_64-pc-windows-msvc.zip")
QDRANT_ZIP_SHA256 = "7a5290b9ef1b204b250a1626ddafec580647ba3cc62ba1630b3a8efdc2718b32"
QDRANT_URL = os.environ.get("QDRANT_URL", "http://localhost:6333")

REPO_ROOT = Path(__file__).resolve().parent.parent
QDRANT_DATA = REPO_ROOT / ".rag" / "docs" / "qdrant"
RAG_DIR = Path(os.environ.get("RAG_DIR", Path.home() / ".mcrt-rag"))
QDRANT_BIN = RAG_DIR / "bin" / "qdrant.exe"
LOG_DIR = RAG_DIR / "logs"
QDRANT_LOG = LOG_DIR / "qdrant.log"
READY_TIMEOUT_S = 60


def http_ok(url, timeout=3):
    try:
        with urllib.request.urlopen(url, timeout=timeout) as r:
            return r.status < 400
    except Exception:
        return False


def qdrant_listening():
    return http_ok(QDRANT_URL + "/readyz") or http_ok(QDRANT_URL + "/")


def install_qdrant(log):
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
            raise RuntimeError(f"sha256 mismatch for qdrant zip: {digest}")
        QDRANT_BIN.parent.mkdir(parents=True, exist_ok=True)
        with zipfile.ZipFile(zpath) as z:
            z.extract("qdrant.exe", QDRANT_BIN.parent)
    log("qdrant installed")


@contextlib.contextmanager
def _start_lock(timeout_s):
    """Hold RAG_DIR/qdrant.start.lock so two processes never start two Qdrants."""
    try:
        import msvcrt
    except ImportError:  # not Windows: no lock, the RAG is Windows-native anyway
        yield
        return
    RAG_DIR.mkdir(parents=True, exist_ok=True)
    with open(RAG_DIR / "qdrant.start.lock", "a+b") as f:
        deadline = time.monotonic() + timeout_s
        while True:
            try:
                f.seek(0)
                msvcrt.locking(f.fileno(), msvcrt.LK_NBLCK, 1)
                break
            except OSError:
                if time.monotonic() > deadline:
                    raise RuntimeError("another process is starting Qdrant and did not finish "
                                       f"in {timeout_s}s (see {QDRANT_LOG})")
                time.sleep(0.5)
        try:
            yield
        finally:
            f.seek(0)
            msvcrt.locking(f.fileno(), msvcrt.LK_UNLCK, 1)


def _spawn(env, log_file):
    # No console and no inherited stdio: Qdrant outlives the terminal or MCP
    # server that started it and never writes into an MCP server's stdout.
    # Breaking away from the parent's job object keeps it alive if that job
    # kills its processes on close; some jobs forbid it, then retry without.
    kw = dict(env=env, cwd=str(RAG_DIR), stdin=subprocess.DEVNULL,
              stdout=log_file, stderr=log_file, close_fds=True)
    if os.name != "nt":
        return subprocess.Popen([str(QDRANT_BIN)], start_new_session=True, **kw)
    flags = subprocess.DETACHED_PROCESS | subprocess.CREATE_NEW_PROCESS_GROUP
    try:
        return subprocess.Popen([str(QDRANT_BIN)],
                                creationflags=flags | subprocess.CREATE_BREAKAWAY_FROM_JOB, **kw)
    except OSError:
        return subprocess.Popen([str(QDRANT_BIN)], creationflags=flags, **kw)


def ensure_qdrant(log, install=True):
    """Make sure Qdrant answers at QDRANT_URL. Returns the pid it started,
    or None if it was already running. Raises RuntimeError with the reason
    when it cannot be started. install=False (MCP server) never downloads:
    a missing binary means the RAG was never built on this machine."""
    if qdrant_listening():
        return None
    host = urllib.parse.urlparse(QDRANT_URL).hostname
    if host not in ("localhost", "127.0.0.1", "::1"):
        raise RuntimeError(f"Qdrant is not answering at {QDRANT_URL} (not a local URL, "
                           "so it is not started here)")
    with _start_lock(READY_TIMEOUT_S + 10):
        if qdrant_listening():  # another process started it while we waited
            return None
        if install:
            install_qdrant(log)
        elif not QDRANT_BIN.exists():
            raise RuntimeError(f"Qdrant is not running at {QDRANT_URL} and is not installed "
                               f"({QDRANT_BIN}). Run the 'RAG: Build' VS Code task once.")
        QDRANT_DATA.mkdir(parents=True, exist_ok=True)
        LOG_DIR.mkdir(parents=True, exist_ok=True)
        env = dict(os.environ, QDRANT__STORAGE__STORAGE_PATH=str(QDRANT_DATA))
        with open(QDRANT_LOG, "ab") as lf:
            proc = _spawn(env, lf)
        (RAG_DIR / "qdrant.pid").write_text(str(proc.pid))
        log(f"qdrant was not running; started it (pid {proc.pid}), waiting for {QDRANT_URL} ...")
        for _ in range(READY_TIMEOUT_S):
            if http_ok(QDRANT_URL + "/readyz"):
                log(f"qdrant up at {QDRANT_URL} (pid {proc.pid})")
                return proc.pid
            if proc.poll() is not None:
                raise RuntimeError(f"qdrant exited with code {proc.returncode} before it was "
                                   f"ready (see {QDRANT_LOG})")
            time.sleep(1)
        raise RuntimeError(f"qdrant did not become ready in {READY_TIMEOUT_S}s (see {QDRANT_LOG})")
