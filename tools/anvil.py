"""Lector (y escritor mínimo) de NBT y region files Anvil (.mca) de Minecraft Java.

Soporta el formato "flattening" (Java 1.13+):
  * 1.18+  : chunk raíz con "sections" -> "block_states" {palette, data}
  * 1.13-1.17: "Level" -> "Sections" -> "Palette" + "BlockStates"
    (antes de 1.16 / DataVersion 2529 los índices cruzan límites de long)
Los mundos anteriores a 1.13 (IDs numéricos) no se soportan.
"""
from __future__ import annotations

import gzip
import io
import math
import struct
import zlib
from typing import Any, Iterator

# --------------------------------------------------------------------------- NBT
TAG_END, TAG_BYTE, TAG_SHORT, TAG_INT, TAG_LONG, TAG_FLOAT, TAG_DOUBLE = range(7)
TAG_BYTE_ARRAY, TAG_STRING, TAG_LIST, TAG_COMPOUND, TAG_INT_ARRAY, TAG_LONG_ARRAY = range(7, 13)


class _Reader:
    __slots__ = ("b", "p")

    def __init__(self, data: bytes):
        self.b = data
        self.p = 0

    def take(self, n: int) -> bytes:
        v = self.b[self.p:self.p + n]
        self.p += n
        return v

    def unpack(self, fmt: str) -> Any:
        s = struct.calcsize(fmt)
        v = struct.unpack_from(fmt, self.b, self.p)
        self.p += s
        return v[0] if len(v) == 1 else v

    def string(self) -> str:
        n = self.unpack(">H")
        return self.take(n).decode("utf-8", errors="replace")

    def payload(self, tag: int) -> Any:
        if tag == TAG_BYTE: return self.unpack(">b")
        if tag == TAG_SHORT: return self.unpack(">h")
        if tag == TAG_INT: return self.unpack(">i")
        if tag == TAG_LONG: return self.unpack(">q")
        if tag == TAG_FLOAT: return self.unpack(">f")
        if tag == TAG_DOUBLE: return self.unpack(">d")
        if tag == TAG_BYTE_ARRAY:
            n = self.unpack(">i")
            return self.take(n)
        if tag == TAG_STRING: return self.string()
        if tag == TAG_LIST:
            sub = self.unpack(">b")
            n = self.unpack(">i")
            return [self.payload(sub) for _ in range(max(n, 0))]
        if tag == TAG_COMPOUND:
            out = {}
            while True:
                t = self.unpack(">b")
                if t == TAG_END:
                    return out
                name = self.string()
                out[name] = self.payload(t)
        if tag == TAG_INT_ARRAY:
            n = self.unpack(">i")
            v = struct.unpack_from(f">{n}i", self.b, self.p)
            self.p += 4 * n
            return list(v)
        if tag == TAG_LONG_ARRAY:
            n = self.unpack(">i")
            v = struct.unpack_from(f">{n}q", self.b, self.p)
            self.p += 8 * n
            return list(v)
        raise ValueError(f"tag NBT desconocido {tag}")


def read_nbt(data: bytes) -> dict:
    """Lee un NBT sin comprimir (compound raíz con nombre)."""
    r = _Reader(data)
    tag = r.unpack(">b")
    if tag != TAG_COMPOUND:
        raise ValueError("NBT raíz no es compound")
    r.string()
    return r.payload(TAG_COMPOUND)


def read_nbt_file_bytes(data: bytes) -> dict:
    if data[:2] == b"\x1f\x8b":
        data = gzip.decompress(data)
    elif data[:1] == b"\x78":
        data = zlib.decompress(data)
    return read_nbt(data)


# Escritor mínimo (para generar mundos de prueba). Tipos: usar clases marcadoras.
class Byte(int): pass
class Short(int): pass
class Long(int): pass
class LongArray(list): pass
class IntArray(list): pass


def _write_payload(out: io.BytesIO, v: Any) -> int:
    if isinstance(v, Byte): out.write(struct.pack(">b", v)); return TAG_BYTE
    if isinstance(v, Short): out.write(struct.pack(">h", v)); return TAG_SHORT
    if isinstance(v, Long): out.write(struct.pack(">q", v)); return TAG_LONG
    if isinstance(v, bool): out.write(struct.pack(">b", int(v))); return TAG_BYTE
    if isinstance(v, int): out.write(struct.pack(">i", v)); return TAG_INT
    if isinstance(v, float): out.write(struct.pack(">d", v)); return TAG_DOUBLE
    if isinstance(v, str):
        b = v.encode(); out.write(struct.pack(">H", len(b))); out.write(b); return TAG_STRING
    if isinstance(v, LongArray):
        out.write(struct.pack(">i", len(v))); out.write(struct.pack(f">{len(v)}q", *v)); return TAG_LONG_ARRAY
    if isinstance(v, IntArray):
        out.write(struct.pack(">i", len(v))); out.write(struct.pack(f">{len(v)}i", *v)); return TAG_INT_ARRAY
    if isinstance(v, dict):
        for k, x in v.items():
            buf = io.BytesIO(); t = _write_payload(buf, x)
            kb = k.encode(); out.write(struct.pack(">bH", t, len(kb))); out.write(kb); out.write(buf.getvalue())
        out.write(b"\x00"); return TAG_COMPOUND
    if isinstance(v, list):
        bufs = []; sub = TAG_END
        for x in v:
            b = io.BytesIO(); sub = _write_payload(b, x); bufs.append(b.getvalue())
        out.write(struct.pack(">bi", sub, len(v))); [out.write(b) for b in bufs]; return TAG_LIST
    raise TypeError(type(v))


def write_nbt(root: dict, name: str = "") -> bytes:
    out = io.BytesIO()
    nb = name.encode()
    out.write(struct.pack(">bH", TAG_COMPOUND, len(nb))); out.write(nb)
    body = io.BytesIO(); _write_payload(body, root); out.write(body.getvalue())
    return out.getvalue()


# --------------------------------------------------------------------------- Anvil
def region_chunks(data: bytes) -> Iterator[tuple[int, int, dict]]:
    """Itera (lx, lz, nbt) de los chunks presentes en un .mca."""
    if len(data) < 8192:
        return
    for i in range(1024):
        loc = struct.unpack_from(">I", data, i * 4)[0]
        off, cnt = loc >> 8, loc & 0xFF
        if off == 0 or cnt == 0:
            continue
        start = off * 4096
        if start + 5 > len(data):
            continue
        length, comp = struct.unpack_from(">IB", data, start)
        raw = data[start + 5:start + 4 + length]
        if comp & 0x80:
            continue  # chunk en archivo externo .mcc (muy raro): se omite
        if comp == 1:
            raw = gzip.decompress(raw)
        elif comp == 2:
            raw = zlib.decompress(raw)
        elif comp == 3:
            pass
        elif comp == 4:
            raise ValueError("Chunk comprimido con LZ4 (opción de servidor 1.20.5+) no soportado")
        else:
            continue
        yield i % 32, i // 32, read_nbt(raw)


def _unpack_indices(longs: list[int], bits: int, count: int, spanning: bool) -> list[int]:
    mask = (1 << bits) - 1
    out = [0] * count
    if not spanning:
        per = 64 // bits
        i = 0
        for lv in longs:
            v = lv & 0xFFFFFFFFFFFFFFFF
            for _ in range(per):
                if i >= count:
                    return out
                out[i] = v & mask
                v >>= bits
                i += 1
        return out
    # Pre-1.16: los valores cruzan longs
    big = 0
    for j, lv in enumerate(longs):
        big |= (lv & 0xFFFFFFFFFFFFFFFF) << (64 * j)
    for i in range(count):
        out[i] = (big >> (i * bits)) & mask
    return out


def chunk_sections(chunk: dict) -> Iterator[tuple[int, int, int, list[tuple[str, dict]], list[int] | None]]:
    """Itera (chunkX, chunkZ, sectionY, palette[(name, props)], indices|None)."""
    data_version = chunk.get("DataVersion", 0)
    if "sections" in chunk:  # 1.18+
        cx, cz = chunk.get("xPos", 0), chunk.get("zPos", 0)
        for sec in chunk["sections"]:
            bs = sec.get("block_states")
            if not bs:
                continue
            pal = [(p.get("Name", "minecraft:air"), p.get("Properties", {})) for p in bs.get("palette", [])]
            if not pal:
                continue
            longs = bs.get("data")
            if longs is None or len(pal) == 1:
                yield cx, cz, sec.get("Y", 0), pal, None
            else:
                bits = max(4, math.ceil(math.log2(len(pal))))
                yield cx, cz, sec.get("Y", 0), pal, _unpack_indices(longs, bits, 4096, False)
        return
    level = chunk.get("Level")
    if level is None:
        return
    cx, cz = level.get("xPos", 0), level.get("zPos", 0)
    if "Sections" not in level:
        return
    for sec in level["Sections"]:
        if "Palette" not in sec:
            if "Blocks" in sec:
                raise ValueError("Mundo anterior a 1.13 (IDs numéricos): no soportado; actualízalo en Minecraft 1.13+")
            continue
        pal = [(p.get("Name", "minecraft:air"), p.get("Properties", {})) for p in sec["Palette"]]
        longs = sec.get("BlockStates")
        if not longs:
            continue
        bits = max(4, math.ceil(math.log2(len(pal)))) if len(pal) > 1 else 4
        spanning = data_version < 2529
        yield cx, cz, sec.get("Y", 0), pal, _unpack_indices(longs, bits, 4096, spanning)
