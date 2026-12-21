#!/usr/bin/env python3
"""Simulacion CPU del artefacto de borde vanilla (mcrt PR #27).

Reproduce el muestreo del shader (coneSample/coneBilinear de
shaders/pathtrace.glsl) sobre un atlas sintetico con casillas de 16 px
pegadas sin gutter, mips 0..2 (cap BC7) generados por promedio 2x2 de
todo el atlas, y el footprint anisotropico del ray cone.

Pregunta: ¿la linea gris/brillante en la arista es bleeding de la
casilla vecina, o el texel del borde estirado por los taps
anisotropicos recortados (clamp) a la casilla?

Casilla de tronco: interior marron, columna del borde palida.
Casilla vecina: gris piedra. Si hubiera bleeding, el color tenderia
al gris vecino; si es estirado, tendera al texel palido del borde y
la banda medira ~medio spread de taps.
"""
import numpy as np

TILE = 16
ATLAS = 64  # 4x4 casillas
BROWN = np.array([0.42, 0.30, 0.18])
EDGE = np.array([0.71, 0.53, 0.48])   # texel palido del borde (tronco/lava clara)
GRAY = np.array([0.55, 0.55, 0.56])   # casilla vecina (piedra)

def build_atlas():
    a = np.tile(GRAY, (ATLAS, ATLAS, 1))
    # casilla objetivo en (16,16): interior marron, borde derecho palido
    a[16:32, 16:32] = BROWN
    a[16:32, 31] = EDGE
    a[16:32, 16] = EDGE
    return a

def mips(atlas):
    levels = [atlas]
    while len(levels) < 3:  # cap BC7: casilla 16 -> mips 0..2
        p = levels[-1]
        levels.append(p.reshape(p.shape[0]//2, 2, p.shape[1]//2, 2, 3).mean(axis=(1, 3)))
    return levels

LEVELS = mips(build_atlas())
RECT = np.array([16/ATLAS, 16/ATLAS, TILE/ATLAS, TILE/ATLAS])  # xy, zw

def cone_bilinear(uv, lod):
    """Copia de coneBilinear: texelFetch con indices recortados a la casilla."""
    img = LEVELS[lod]
    size = np.array(img.shape[1::-1], dtype=float)
    p = uv * size - 0.5
    base = np.floor(p).astype(int)
    f = p - base
    lo = np.floor(RECT[:2] * size).astype(int)
    hi = np.ceil((RECT[:2] + RECT[2:]) * size).astype(int) - 1
    def fetch(ix, iy):
        return img[min(max(iy, lo[1]), hi[1]), min(max(ix, lo[0]), hi[0])]
    c00, c10 = fetch(base[0], base[1]), fetch(base[0]+1, base[1])
    c01, c11 = fetch(base[0], base[1]+1), fetch(base[0]+1, base[1]+1)
    return (c00*(1-f[0]) + c10*f[0])*(1-f[1]) + (c01*(1-f[0]) + c11*f[0])*f[1]

def cone_sample(uv, rho_major_texels, rho_minor_texels, margin_limit=False):
    """Copia de coneSample: taps a lo largo de U, lod desde el eje menor.

    margin_limit=True aplica el arreglo propuesto: el spread de taps
    se acota al margen hasta el borde de la casilla, para que ningun
    tap caiga fuera y el texel del borde no se estire en banda.
    """
    size = ATLAS
    ddx = min(rho_major_texels, TILE * 0.25) / size  # cap cuarto de casilla
    if margin_limit:
        margin = min(uv[0] - RECT[0], RECT[0] + RECT[2] - uv[0])
        ddx = min(ddx, 2.0 * max(margin, 0.0))
    if rho_major_texels < 1 and rho_minor_texels < 1:
        tc = np.clip(np.floor(uv * size).astype(int), [16, 16], [31, 31])
        return LEVELS[0][tc[1], tc[0]]
    lod = float(np.clip(np.log2(max(rho_minor_texels, 1.0)), 0, 2))
    lod0, lod1 = int(np.floor(lod)), min(int(np.floor(lod)) + 1, 2)
    lf = lod - lod0
    taps = int(np.clip(np.ceil(rho_major_texels / max(rho_minor_texels, 1.0)), 1, 8))
    acc = np.zeros(3)
    for i in range(taps):
        f = (i + 0.5) / taps - 0.5
        suv = uv + np.array([ddx * f, 0.0])
        c = cone_bilinear(suv, lod0)
        if lf > 0 and lod1 != lod0:
            c = c * (1 - lf) + cone_bilinear(suv, lod1) * lf
        acc += c
    return acc / taps

def scanline(rho_major, rho_minor, margin_limit):
    """Color al acercarse al borde derecho de la casilla (u local 0..1)."""
    out = []
    for u_local in np.linspace(0.70, 0.999, 31):
        uv = np.array([RECT[0] + u_local * RECT[2], RECT[1] + 0.5 * RECT[3]])
        out.append((u_local, cone_sample(uv, rho_major, rho_minor, margin_limit)))
    return out

if __name__ == "__main__":
    # Footprint tipo tronco: rhoMinor ~0.6 texels, slant ~3.3 -> rhoMajor ~2
    # Cara rasante / lava lejana: rhoMajor mayor.
    for rho_major, rho_minor in [(2.0, 0.6), (4.0, 0.6), (4.0, 2.0)]:
        print(f"\nrhoMajor={rho_major} rhoMinor={rho_minor} texels")
        for label, ml in [("actual   ", False), ("con margen", True)]:
            row = scanline(rho_major, rho_minor, ml)
            # banda: u donde el color se acerca mas al borde palido que al marron
            band = [u for u, c in row
                    if np.linalg.norm(c - EDGE) < np.linalg.norm(c - BROWN)]
            gray = [u for u, c in row
                    if np.linalg.norm(c - GRAY) < np.linalg.norm(c - BROWN)
                    and np.linalg.norm(c - GRAY) < np.linalg.norm(c - EDGE)]
            print(f"  {label}: banda palida desde u={min(band) if band else float('nan'):.3f} "
                  f"({(1-min(band))*TILE if band else 0:.1f} texels), "
                  f"pixeles tipo-gris-vecino={len(gray)}, "
                  f"color en u=0.90 {np.round(dict(row)[0.90] if 0.90 in dict(row) else row[20][1], 3)}")
    print("\nInterior marron", BROWN, "borde palido", EDGE, "vecino gris", GRAY)

# --- BC7 modo 6 tal como encodeBc7Block en Resources.cpp ---
WEIGHTS = np.array([0,4,9,13,17,21,26,30,34,38,43,47,51,55,60,64], dtype=float)
def bc7_roundtrip(block):
    """block: 4x4x3 en 0..255. Extremos = min/max por canal (caja)."""
    px = block.reshape(16, 3).astype(float)
    mn, mx = px.min(axis=0), px.max(axis=0)
    d = mx - mn
    len2 = (d * d).sum()
    t = np.clip(((px - mn) * d).sum(axis=1) / max(len2, 1e-9), 0, 1)
    idx = np.argmin(np.abs(t[:, None] * 64 - WEIGHTS[None, :]), axis=1)
    w = WEIGHTS[idx] / 64.0
    return (mn[None, :] + w[:, None] * d[None, :]).reshape(4, 4, 3)

def bc7_tile_test():
    # Casilla tronco 16x16: columnas marrones variadas, borde palido
    rng = np.random.default_rng(7)
    tile = np.zeros((16, 16, 3))
    base = np.array([107, 85, 50.0])
    for x in range(16):
        shade = 0.75 + 0.5 * ((x * 7) % 5) / 4.0
        tile[:, x] = base * shade
    tile[:, 15] = [168, 140, 110]   # borde palido
    tile[:, 14] = [140, 110, 75]
    tile += rng.normal(0, 6, tile.shape)
    out = np.zeros_like(tile)
    for by in range(4):
        for bx in range(4):
            out[by*4:by*4+4, bx*4:bx*4+4] = bc7_roundtrip(tile[by*4:by*4+4, bx*4:bx*4+4])
    print("\nBC7 tronco: error medio por columna de bloques (RGB):")
    for bx in range(4):
        err = np.abs(out[:, bx*4:bx*4+4] - tile[:, bx*4:bx*4+4]).mean(axis=(0, 1))
        print(f"  bloque x={bx*4:2d}-{bx*4+3:2d}: err {np.round(err,1)} "
              f"columna {bx*4+3} orig {np.round(tile[0,bx*4+3],0)} -> bc7 {np.round(out[0,bx*4+3],0)}")
    # Lava: naranja con texels claros en el borde
    lava = np.tile(np.array([207.0, 80, 20]), (16, 16, 1))
    lava[::3, ::4] = [255, 180, 60]
    lava[:, 15] = [255, 200, 90]
    lout = np.zeros_like(lava)
    for by in range(4):
        for bx in range(4):
            lout[by*4:by*4+4, bx*4:bx*4+4] = bc7_roundtrip(lava[by*4:by*4+4, bx*4:bx*4+4])
    print("BC7 lava: columna 12 orig", lava[0,12], "-> bc7", np.round(lout[0,12],0),
          "| columna 8 orig", lava[0,8], "-> bc7", np.round(lout[0,8],0))

if __name__ == "__main__":
    bc7_tile_test()

def bc7_misaligned_test():
    # Atlas: casilla tronco 16px en x=18 (desalineada 2 mod 4), vecina gris a la derecha
    atlas = np.tile(np.array([140.0, 140, 142]), (16, 48, 1))
    rng = np.random.default_rng(3)
    for x in range(16):
        shade = 0.75 + 0.5 * ((x * 7) % 5) / 4.0
        atlas[:, 18 + x] = np.array([107, 85, 50.0]) * shade
    atlas[:, 33] = [140, 110, 75]
    atlas += rng.normal(0, 5, atlas.shape)
    out = np.zeros_like(atlas)
    for by in range(4):
        for bx in range(12):
            out[by*4:by*4+4, bx*4:bx*4+4] = bc7_roundtrip(atlas[by*4:by*4+4, bx*4:bx*4+4])
    print("\nBC7 casilla desalineada (x=18): columnas del borde derecho")
    for x in range(28, 36):
        print(f"  atlas x={x} (local {x-18:2d}): orig {np.round(atlas[0,x],0)} -> bc7 {np.round(out[0,x],0)}")
    # Alineada para comparar
    atlas2 = np.tile(np.array([140.0, 140, 142]), (16, 48, 1))
    atlas2[:, 16:32] = atlas[:, 18:34]
    out2 = np.zeros_like(atlas2)
    for by in range(4):
        for bx in range(12):
            out2[by*4:by*4+4, bx*4:bx*4+4] = bc7_roundtrip(atlas2[by*4:by*4+4, bx*4:bx*4+4])
    print("BC7 casilla alineada (x=16): borde local 14/15")
    for x in [30, 31]:
        print(f"  atlas x={x} (local {x-16:2d}): orig {np.round(atlas2[0,x],0)} -> bc7 {np.round(out2[0,x],0)}")

if __name__ == "__main__":
    bc7_misaligned_test()

def cone_sample_edge_nearest(uv, rho_major, rho_minor):
    """Arreglo: a menos de 1 texel del borde de la casilla, texel exacto
    (como el mip0 NEAREST pre-PR27); el filtrado del cono sigue en el
    interior. Asi el borde no se promedia ni se estira."""
    margin_texels = min(uv[0] - RECT[0], RECT[0] + RECT[2] - uv[0],
                        uv[1] - RECT[1], RECT[1] + RECT[3] - uv[1]) * ATLAS
    if margin_texels < 1.0:
        tc = np.clip(np.floor(uv * ATLAS).astype(int), [16, 16], [31, 31])
        return LEVELS[0][tc[1], tc[0]]
    return cone_sample(uv, rho_major, rho_minor)

def edge_nearest_test():
    print("\nBorde con texel exacto (arreglo) vs actual, rhoMajor=4 rhoMinor=0.6:")
    for u_local in [0.85, 0.90, 0.94, 0.97, 0.999]:
        uv = np.array([RECT[0] + u_local * RECT[2], RECT[1] + 0.5 * RECT[3]])
        print(f"  u={u_local:.3f} actual {np.round(cone_sample(uv,4,0.6),3)} "
              f"arreglo {np.round(cone_sample_edge_nearest(uv,4,0.6),3)}")

if __name__ == "__main__":
    edge_nearest_test()
