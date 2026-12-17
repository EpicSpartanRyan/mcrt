"""Rellena la caché de mcschemora usando curl, para redes con proxy TLS corporativo.

mcschemora descarga sus catálogos y texturas desde raw.githubusercontent.com con
un cliente Rust (ureq + rustls + webpki-roots) que solo confía en las CA públicas
incluidas en el binario e ignora SSL_CERT_FILE. Detrás de un proxy que re-firma
TLS falla con "invalid peer certificate: UnknownIssuer".

Este script ejecuta mcschemora en modo offline, lee del error qué archivo de caché
falta, lo descarga con curl (que sí respeta el CA bundle del sistema/proxy) y repite
hasta que la operación pide nada más. En una red normal NO hace falta: mcschemora
descarga solo.

Uso:
    python tools/prefetch_mcschemora_cache.py [--version latest] [--schem archivo.schem]
"""
from __future__ import annotations

import argparse
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

import mcschemora as m

MISS = re.compile(r"Offline cache miss or invalid cached file: (\S+?)\.?\s+Fetch")


def url_for(path: Path, cache: Path) -> str:
    rel = path.relative_to(cache).as_posix()
    repo, sha, rest = rel.split("/", 2)
    if repo == "minecraft-data":
        return f"https://raw.githubusercontent.com/PrismarineJS/minecraft-data/{sha}/data/{rest}"
    if repo == "minecraft-assets" and rest == "tree.json":
        return f"https://api.github.com/repos/PrismarineJS/minecraft-assets/git/trees/{sha}?recursive=1"
    if repo == "minecraft-assets":
        return f"https://raw.githubusercontent.com/PrismarineJS/minecraft-assets/{sha}/data/{rest}"
    raise RuntimeError(f"No sé de dónde descargar {rel}")


def fetch(url: str, dest: Path) -> None:
    dest.parent.mkdir(parents=True, exist_ok=True)
    local = Path(tempfile.gettempdir()) / "mcs-assets-sparse"
    marker = "/PrismarineJS/minecraft-assets/"
    if marker in url and (local / ".git").exists():
        rel = url.split(marker, 1)[1].split("/", 1)[1]  # quita el sha
        src = local / rel
        if src.is_file():
            import shutil
            shutil.copyfile(src, dest)
            return
    tmp = dest.with_suffix(dest.suffix + ".part")
    cmd = ["curl", "-fsSL", "--retry", "3", "-o", str(tmp), url]
    ca = os.environ.get("SSL_CERT_FILE")
    if ca:
        cmd[1:1] = ["--cacert", ca]
    subprocess.run(cmd, check=True)
    tmp.replace(dest)


RENDER_ASSET_DIRS = ("data/1.21.6", "data/common")  # mcschemora renderiza con assets 1.21.6


def git_assets_checkout(sha: str) -> Path:
    """Clon parcial (sin blobs) + sparse checkout solo de las carpetas que usa el render."""
    work = Path(tempfile.gettempdir()) / "mcs-assets-sparse"
    if not (work / ".git").exists():
        subprocess.run(["git", "clone", "-q", "--filter=blob:none", "--no-checkout", "--sparse",
                        "https://github.com/PrismarineJS/minecraft-assets.git", str(work)], check=True)
        subprocess.run(["git", "-C", str(work), "sparse-checkout", "set", *RENDER_ASSET_DIRS], check=True)
        subprocess.run(["git", "-C", str(work), "checkout", "-q", sha], check=True)
    return work


def git_tree_json(sha: str, dest: Path) -> None:
    """Fallback si api.github.com no es accesible: arma el mismo JSON que la API de
    árboles de GitHub con git ls-tree (tamaños reales para los blobs descargados)."""
    import json
    work = git_assets_checkout(sha)
    sizes = {}
    out = subprocess.run(["git", "-C", str(work), "cat-file", "--batch-all-objects",
                          "--batch-check=%(objectname) %(objecttype) %(objectsize)"],
                         check=True, capture_output=True, text=True).stdout
    for line in out.splitlines():
        obj, typ, size = line.split()
        if typ == "blob":
            sizes[obj] = int(size)
    out = subprocess.run(["git", "-C", str(work), "ls-tree", "-r", "-t", sha],
                         check=True, capture_output=True, text=True).stdout
    tree = []
    for line in out.splitlines():
        meta, path = line.split("\t", 1)
        mode, typ, obj = meta.split()
        entry = {"path": path, "mode": mode, "type": typ, "sha": obj}
        if typ == "blob":
            entry["size"] = sizes.get(obj, 0)
        tree.append(entry)
    dest.parent.mkdir(parents=True, exist_ok=True)
    dest.write_text(json.dumps({"sha": sha, "tree": tree, "truncated": False}))


def fill_visual_blobs(cache: Path, version: str = "1.21.6") -> int:
    """Escribe en <cache>/minecraft-assets/blobs/<sha> los blobs git de texturas/modelos
    que index.json lista para la versión de render."""
    import json
    idx = next((cache / "minecraft-assets").glob("*/index.json"))
    sha = idx.parent.name
    files = json.loads(idx.read_text())[version]["files"]
    work = git_assets_checkout(sha)
    blobs = cache / "minecraft-assets" / "blobs"
    blobs.mkdir(parents=True, exist_ok=True)
    want = [f["hash"] for f in files if not (blobs / f["hash"]).exists()]
    if not want:
        return 0
    proc = subprocess.run(["git", "-C", str(work), "cat-file", "--batch"],
                          input=("\n".join(want) + "\n").encode(), capture_output=True, check=True)
    data, pos, n = proc.stdout, 0, 0
    for h in want:
        nl = data.index(b"\n", pos)
        header = data[pos:nl].split()
        pos = nl + 1
        if header[1] == b"missing":
            continue
        size = int(header[2])
        (blobs / h).write_bytes(data[pos:pos + size])
        pos += size + 1
        n += 1
    return n


def run_until_cached(action, cache: Path, limit: int = 5000) -> None:
    for _ in range(limit):
        try:
            action()
            return
        except Exception as exc:  # mcschemora lanza ValueError con la ruta faltante
            msg = str(exc)
            if "Offline visual cache miss" in msg:
                n = fill_visual_blobs(cache)
                print(f"blobs de texturas escritos: {n}", flush=True)
                if n == 0:
                    raise
                continue
            hit = MISS.search(msg)
            if not hit:
                raise
            path = Path(hit.group(1))
            url = url_for(path, cache)
            print("fetch", url, flush=True)
            try:
                fetch(url, path)
            except subprocess.CalledProcessError:
                if path.name != "tree.json":
                    raise
                print("  api.github.com no accesible; usando git ls-tree", flush=True)
                git_tree_json(path.parent.name, path)
    raise RuntimeError("Demasiados archivos; aborta")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--version", default="latest")
    ap.add_argument("--schem", help="Además, prepara todo lo necesario para exportar este .schem a GLB")
    args = ap.parse_args()

    data = m.MinecraftData(offline=True)
    cache = data.cache_dir
    run_until_cached(lambda: data.prepare(args.version, visuals=True), cache)
    if args.schem:
        def export() -> None:
            s = m.Schematic.load(args.schem, data=data)
            with tempfile.TemporaryDirectory() as td:
                s.export_glb(Path(td) / "probe.glb")
        run_until_cached(export, cache)
    print("cache ok:", cache)
    return 0


if __name__ == "__main__":
    sys.exit(main())
