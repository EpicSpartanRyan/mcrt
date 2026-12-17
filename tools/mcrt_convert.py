#!/usr/bin/env python3
"""Convierte un schematic de Minecraft a GLB texturizado usando mcschemora.

    python tools/mcrt_convert.py entrada.schem salida.glb [--offline] [--cache-dir DIR]

Equivale al CLI de mcschemora:

    mcschemora render entrada.schem salida.glb --force

mcschemora detecta el formato (.schem Sponge v1-3, .schematic MCEdit, .litematic,
.nbt de estructura, .mcstructure), resuelve modelos/texturas de la versión de Minecraft
correspondiente (los renderiza con los assets de Java 1.21.6) y escribe un GLB con un
nodo por bloque llamado "minecraft:<id>[<estado>]". mcrt usa ese nombre para decidir
emisión, agua y tintes.
"""
from __future__ import annotations

import argparse
import sys
import time
from pathlib import Path


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("input")
    ap.add_argument("output")
    ap.add_argument("--offline", action="store_true", help="usar solo la caché de mcschemora")
    ap.add_argument("--cache-dir", help="caché de datos de Minecraft de mcschemora")
    args = ap.parse_args()

    try:
        import mcschemora as m
    except ImportError:
        print("ERROR: falta mcschemora. Instálalo con:  python -m pip install mcschemora", flush=True)
        return 3

    t0 = time.perf_counter()
    src = Path(args.input)
    if not src.is_file():
        print(f"ERROR: no existe {src}", flush=True)
        return 2
    print(f"mcschemora {m.__version__}: leyendo {src.name}", flush=True)
    data = m.MinecraftData(args.cache_dir, offline=args.offline)
    try:
        schem = m.Schematic.load(src, data=data)
    except Exception as exc:  # noqa: BLE001 - mensaje claro para la UI
        msg = str(exc)
        print(f"ERROR al leer el schematic: {msg}", flush=True)
        if "UnknownIssuer" in msg or "certificate" in msg:
            print("Pista: un proxy TLS intercepta la descarga de datos de Minecraft. Ejecuta\n"
                  "  python tools/prefetch_mcschemora_cache.py --schem <archivo>\n"
                  "y vuelve a convertir con --offline.", flush=True)
        return 4
    print(f"Versión Minecraft: {schem.version}  regiones: {', '.join(schem.regions)}", flush=True)
    out = Path(args.output)
    out.parent.mkdir(parents=True, exist_ok=True)
    tmp = out.with_suffix(".tmp.glb")
    try:
        diagnostics = schem.export_glb(tmp)
    except Exception as exc:  # noqa: BLE001
        print(f"ERROR al exportar GLB: {exc}", flush=True)
        return 5
    tmp.replace(out)
    # Resumen de diagnósticos (aproximaciones visuales de mcschemora)
    seen: dict[str, int] = {}
    for d in diagnostics:
        seen[d] = seen.get(d, 0) + 1
    for d, n in list(seen.items())[:12]:
        print(f"  aviso x{n}: {d}", flush=True)
    print(f"GLB escrito: {out} ({out.stat().st_size / 1e6:.2f} MB) en {time.perf_counter() - t0:.2f} s", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
