#!/usr/bin/env python3
"""Fase 2: zona de un mundo Java (.zip) -> GLB, usando la misma ruta que los .schem.

    python tools/mcrt_world.py info mundo.zip
    python tools/mcrt_world.py convert mundo.zip salida.glb --center X Z --radius R
           [--ymin -64 --ymax 320] [--dimension overworld|nether|end] [--offline] [--save-schem zona.schem]

Lee los region files Anvil dentro del .zip (sin descomprimirlo a disco), recorta la caja
[X-R, X+R] x [ymin, ymax] x [Z-R, Z+R], la vuelca a un Schematic de mcschemora y exporta el
GLB con Schematic.export_glb (mismos modelos/texturas que la ruta .schem).
"""
from __future__ import annotations

import argparse
import json
import sys
import time
import zipfile
from pathlib import PurePosixPath

import anvil

AIR = {"minecraft:air", "minecraft:cave_air", "minecraft:void_air"}


def find_world(z: zipfile.ZipFile) -> tuple[str, str]:
    """Devuelve (prefijo de la carpeta del mundo dentro del zip, ruta de level.dat)."""
    candidates = [n for n in z.namelist() if n.endswith("level.dat") and "/." not in n]
    if not candidates:
        raise SystemExit("ERROR: el .zip no contiene level.dat (¿es un mundo de Java Edition?)")
    level = min(candidates, key=lambda n: n.count("/"))
    prefix = level[: -len("level.dat")]
    return prefix, level


def region_dir(prefix: str, dimension: str) -> str:
    sub = {"overworld": "region/", "nether": "DIM-1/region/", "end": "DIM1/region/"}[dimension]
    return prefix + sub


def list_regions(z: zipfile.ZipFile, rdir: str) -> dict[tuple[int, int], str]:
    out = {}
    for n in z.namelist():
        if n.startswith(rdir) and n.endswith(".mca"):
            parts = PurePosixPath(n).name.split(".")
            if len(parts) == 4 and parts[0] == "r":
                try:
                    out[(int(parts[1]), int(parts[2]))] = n
                except ValueError:
                    pass
    return out


def cmd_info(path: str) -> int:
    with zipfile.ZipFile(path) as z:
        prefix, level = find_world(z)
        root = anvil.read_nbt_file_bytes(z.read(level))
        data = root.get("Data", root)
        regions = list_regions(z, region_dir(prefix, "overworld"))
        xs = [k[0] for k in regions] or [0]
        zs = [k[1] for k in regions] or [0]
        info = {
            "name": data.get("LevelName", PurePosixPath(prefix).name),
            "version": (data.get("Version") or {}).get("Name", f"DataVersion {data.get('DataVersion', '?')}"),
            "dataVersion": data.get("DataVersion", 0),
            "spawnX": data.get("SpawnX", 0), "spawnY": data.get("SpawnY", 64), "spawnZ": data.get("SpawnZ", 0),
            "regionCount": len(regions),
            "minRegionX": min(xs), "maxRegionX": max(xs), "minRegionZ": min(zs), "maxRegionZ": max(zs),
        }
    print(json.dumps(info))
    return 0


def cmd_convert(a: argparse.Namespace) -> int:
    import mcschemora as m

    t0 = time.perf_counter()
    x0, x1 = a.center[0] - a.radius, a.center[0] + a.radius
    z0, z1 = a.center[1] - a.radius, a.center[1] + a.radius
    y0, y1 = a.ymin, a.ymax
    with zipfile.ZipFile(a.world) as z:
        prefix, level = find_world(z)
        root = anvil.read_nbt_file_bytes(z.read(level))
        data = root.get("Data", root)
        version_name = (data.get("Version") or {}).get("Name", "latest")
        regions = list_regions(z, region_dir(prefix, a.dimension))
        print(f"Mundo '{data.get('LevelName', '?')}' versión {version_name}; zona X[{x0},{x1}] Y[{y0},{y1}] Z[{z0},{z1}]",
              flush=True)

        mdata = m.MinecraftData(a.cache_dir, offline=a.offline)
        version = version_name if version_name in mdata.versions else "latest"
        if version != version_name:
            print(f"aviso: mcschemora no tiene catálogo para {version_name}; uso '{version}'", flush=True)
        schem = m.Schematic.create(version=version, data=mdata)
        reg = schem.region(schem.regions[0])

        block_cache: dict[tuple, object] = {}
        placed = skipped = 0
        unknown: dict[str, int] = {}
        need = {(rx, rz) for rx in range(x0 >> 9, (x1 >> 9) + 1) for rz in range(z0 >> 9, (z1 >> 9) + 1)}
        for key in sorted(need):
            name = regions.get(key)
            if not name:
                print(f"  región r.{key[0]}.{key[1]}.mca no existe (zona sin generar)", flush=True)
                continue
            raw = z.read(name)
            for _, _, chunk in anvil.region_chunks(raw):
                for cx, cz, sy, pal, idx in anvil.chunk_sections(chunk):
                    bx, by, bz = cx * 16, sy * 16, cz * 16
                    if bx > x1 or bx + 15 < x0 or bz > z1 or bz + 15 < z0 or by > y1 or by + 15 < y0:
                        continue
                    blocks = []
                    for pi, (bname, props) in enumerate(pal):
                        if bname in AIR:
                            blocks.append(None)
                            continue
                        k = (bname, tuple(sorted(props.items())))
                        b = block_cache.get(k)
                        if b is None:
                            b = m.block(bname, **{str(pk): str(pv) for pk, pv in props.items()})
                            block_cache[k] = b
                        blocks.append(b)
                    batch = []
                    for i in range(4096):
                        b = blocks[idx[i]] if idx is not None else blocks[0]
                        if b is None:
                            continue
                        lx, lz, ly = i & 15, (i >> 4) & 15, i >> 8
                        wx, wy, wz = bx + lx, by + ly, bz + lz
                        if x0 <= wx <= x1 and z0 <= wz <= z1 and y0 <= wy <= y1:
                            batch.append(((wx - x0, wy - y0, wz - z0), b))
                    if not batch:
                        continue
                    try:
                        reg.set_many(batch)
                        placed += len(batch)
                    except ValueError:
                        for pos, b in batch:  # aislar los bloques que el catálogo no conoce
                            try:
                                reg.set(pos, b)
                                placed += 1
                            except ValueError:
                                skipped += 1
                                unknown[b.id] = unknown.get(b.id, 0) + 1
            print(f"  r.{key[0]}.{key[1]}.mca: {placed} bloques hasta ahora ({time.perf_counter() - t0:.1f} s)", flush=True)
    if placed == 0:
        print("ERROR: la zona está vacía (¿centro fuera del mundo generado o rango Y sin bloques?)", flush=True)
        return 6
    if unknown:
        print("aviso: bloques omitidos (no existen en el catálogo): " +
              ", ".join(f"{k} x{v}" for k, v in sorted(unknown.items(), key=lambda kv: -kv[1])[:10]), flush=True)
    if a.save_schem:
        schem.save(a.save_schem)
        print(f"Schematic intermedio: {a.save_schem}", flush=True)
    diags = schem.export_glb(a.output)
    print(f"{placed} bloques ({skipped} omitidos), {len(diags)} avisos de mcschemora; GLB {a.output} "
          f"en {time.perf_counter() - t0:.1f} s", flush=True)
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    i = sub.add_parser("info")
    i.add_argument("world")
    c = sub.add_parser("convert")
    c.add_argument("world")
    c.add_argument("output")
    c.add_argument("--center", type=int, nargs=2, default=[0, 0], metavar=("X", "Z"))
    c.add_argument("--radius", type=int, default=48)
    c.add_argument("--ymin", type=int, default=-64)
    c.add_argument("--ymax", type=int, default=320)
    c.add_argument("--dimension", choices=["overworld", "nether", "end"], default="overworld")
    c.add_argument("--offline", action="store_true")
    c.add_argument("--cache-dir")
    c.add_argument("--save-schem", help="guardar también la zona como .schem")
    a = ap.parse_args()
    if a.cmd == "info":
        return cmd_info(a.world)
    return cmd_convert(a)


if __name__ == "__main__":
    sys.exit(main())
