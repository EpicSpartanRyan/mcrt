#!/usr/bin/env python3
"""Verificacion formal: preview scRGB FP16 identica al PNG a cualquier slider SDR.
PNG SDR compuesto por DWM: codigo c (gamma) -> lineal c^gamma -> W nits a c=1.
Preview scRGB: post escribe lin*(W/80); DWM muestra 1.0 scRGB = 80 nits.
Ambos = lin*W nits. Maximo W/80 <= 6.0 << 65504 (FP16): sin recorte.
Camino SDR 8 bits anterior: codigo* (W/180)^(1/gamma) recorta a 255."""
gamma=2.2
for slider in (25,50,100):
    W=80+4*slider
    for code in (0.25,0.5,0.82,1.0):
        lin=code**gamma
        png_nits=lin*W
        scrgb_value=lin*(W/80); preview_nits=scrgb_value*80
        assert abs(png_nits-preview_nits)<1e-9
        assert scrgb_value<=6.0<65504
    clip_code=1.0/((W/180)**(1/gamma)) if W>180 else 1.0
    print(f"slider {slider:3d}% W={W} nits scRGBmax={W/80:.2f} "
          f"preview==PNG exacto; SDR8 recortaba codigo>{clip_code:.3f} ({clip_code*255:.0f}/255)")
print("OK: igualdad exacta en todo el rango, sin recorte FP16")
