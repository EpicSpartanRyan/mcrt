"""Genera samples/demo_world.zip: un mundo Java (formato Anvil 1.18+) sintético para probar la
fase 2 sin depender de un mundo real. Terreno con colinas, lago, playa, árboles, antorchas,
una piscina de lava y un faro de glowstone. Los region files usan el formato real
(cabecera de 8 KiB, sectores de 4 KiB, chunks NBT comprimidos con zlib, paletas empaquetadas
en longs sin cruzar límites)."""
from __future__ import annotations

import gzip
import io
import math
import struct
import sys
import zipfile
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
import anvil  # noqa: E402
from anvil import Byte, Long, LongArray  # noqa: E402

SEA = 62
DATA_VERSION = 4440  # 1.21.6 aprox.


def height(x: int, z: int) -> int:
    h = 66 + 5 * math.sin(x * 0.11) + 4 * math.cos(z * 0.09) + 3 * math.sin((x + z) * 0.05)
    lake = math.hypot(x - 10, z - 6)
    if lake < 14:
        h -= (14 - lake) * 0.9
    return int(h)


def block_at(x: int, y: int, z: int, h: int) -> str:
    if y < -60:
        return "minecraft:bedrock"
    if y < 0:
        return "minecraft:deepslate"
    if y < h - 3:
        return "minecraft:stone"
    if y < h:
        return "minecraft:sand" if h <= SEA + 1 else "minecraft:dirt"
    if y == h:
        return "minecraft:sand" if h <= SEA + 1 else "minecraft:grass_block[snowy=false]"
    if y <= SEA:
        return "minecraft:water[level=0]"
    return "minecraft:air"


def parse(state: str) -> tuple[str, dict]:
    if "[" not in state:
        return state, {}
    name, rest = state[:-1].split("[", 1)
    return name, dict(kv.split("=") for kv in rest.split(","))


def make_chunk(cx: int, cz: int) -> dict:
    extra: dict[tuple[int, int, int], str] = {}
    # árboles
    for tx, tz in ((-20, -10), (-30, 20), (25, 30), (35, -15), (-5, 35)):
        if cx * 16 - 3 <= tx < cx * 16 + 19 and cz * 16 - 3 <= tz < cz * 16 + 19:
            h = height(tx, tz)
            for dy in range(1, 6):
                extra[(tx, h + dy, tz)] = "minecraft:oak_log[axis=y]"
            for dx in range(-2, 3):
                for dz in range(-2, 3):
                    for dy in (4, 5):
                        if (dx, dz) != (0, 0):
                            extra[(tx + dx, h + dy, tz + dz)] = "minecraft:oak_leaves[distance=1,persistent=true,waterlogged=false]"
            for dx in range(-1, 2):
                for dz in range(-1, 2):
                    extra[(tx + dx, h + 6, tz + dz)] = "minecraft:oak_leaves[distance=1,persistent=true,waterlogged=false]"
    # antorchas en una línea
    for tx in range(-40, 41, 8):
        tz = -25
        extra[(tx, height(tx, tz) + 1, tz)] = "minecraft:torch"
    # faro de glowstone y piscina de lava
    h0 = height(-12, 18)
    for dy in range(1, 5):
        extra[(-12, h0 + dy, 18)] = "minecraft:stone_bricks" if dy < 4 else "minecraft:glowstone"
    for lx in range(28, 32):
        for lz in range(8, 12):
            extra[(lx, height(lx, lz), lz)] = "minecraft:lava[level=0]"

    sections = []
    for sy in range(-4, 20):
        states = []
        for i in range(4096):
            lx, lz, ly = i & 15, (i >> 4) & 15, i >> 8
            x, y, z = cx * 16 + lx, sy * 16 + ly, cz * 16 + lz
            s = extra.get((x, y, z)) or block_at(x, y, z, height(x, z))
            states.append(s)
        palette = sorted(set(states), key=states.index)
        index = {s: i for i, s in enumerate(palette)}
        pal_nbt = []
        for s in palette:
            n, p = parse(s)
            entry = {"Name": n}
            if p:
                entry["Properties"] = p
            pal_nbt.append(entry)
        bs: dict = {"palette": pal_nbt}
        if len(palette) > 1:
            bits = max(4, math.ceil(math.log2(len(palette))))
            per = 64 // bits
            longs = []
            for start in range(0, 4096, per):
                v = 0
                for j, s in enumerate(states[start:start + per]):
                    v |= index[s] << (j * bits)
                if v >= 1 << 63:
                    v -= 1 << 64
                longs.append(v)
            bs["data"] = LongArray(longs)
        sections.append({"Y": Byte(sy), "block_states": bs,
                         "biomes": {"palette": ["minecraft:plains"]}})
    return {"DataVersion": DATA_VERSION, "xPos": cx, "zPos": cz, "yPos": -4, "Status": "minecraft:full",
            "LastUpdate": Long(0), "sections": sections}


def write_region(chunks: dict[tuple[int, int], dict]) -> bytes:
    header = bytearray(8192)
    body = io.BytesIO()
    sector = 2
    for (cx, cz), nbt in chunks.items():
        data = zlib.compress(anvil.write_nbt(nbt))
        payload = struct.pack(">IB", len(data) + 1, 2) + data
        n = (len(payload) + 4095) // 4096
        payload += b"\0" * (n * 4096 - len(payload))
        i = (cx & 31) + (cz & 31) * 32
        struct.pack_into(">I", header, i * 4, (sector << 8) | n)
        body.write(payload)
        sector += n
    return bytes(header) + body.getvalue()


def main() -> None:
    out = Path(sys.argv[1] if len(sys.argv) > 1 else "samples/demo_world.zip")
    regions: dict[tuple[int, int], dict] = {}
    for cx in range(-3, 3):
        for cz in range(-2, 3):
            regions.setdefault((cx >> 5, cz >> 5), {})[(cx, cz)] = make_chunk(cx, cz)
    level = {"Data": {"LevelName": "Mundo de prueba mcrt", "DataVersion": DATA_VERSION,
                      "Version": {"Name": "1.21.6", "Id": DATA_VERSION, "Snapshot": Byte(0)},
                      "SpawnX": 0, "SpawnY": height(0, 0) + 1, "SpawnZ": 0}}
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr("MundoPrueba/level.dat", gzip.compress(anvil.write_nbt(level)))
        for (rx, rz), chunks in regions.items():
            z.writestr(f"MundoPrueba/region/r.{rx}.{rz}.mca", write_region(chunks))
    print("wrote", out, out.stat().st_size, "bytes")


if __name__ == "__main__":
    main()
