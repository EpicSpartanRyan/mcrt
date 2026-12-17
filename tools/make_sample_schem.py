"""Genera samples/demo_house.schem con todos los tipos de material que el renderer
debe manejar: opacos, alpha-test (hojas, flores, pasto), cristal, agua, emisivos
(glowstone, lava, linterna, sea lantern) y bloques con tinte de bioma."""
import sys, random
import mcschemora as m

args = [a for a in sys.argv[1:] if not a.startswith("--")]
out = args[0] if args else "samples/demo_house.schem"
random.seed(7)
data = m.MinecraftData(offline="--offline" in sys.argv)
s = m.Schematic.create(version="1.21.6", data=data)
r = s.region(s.regions[0])
B = m.block
W, D = 24, 24
def put(x, y, z, b):
    r.set((x, y, z), b)

# Terreno: piedra + tierra + pasto (tinte de bioma)
for x in range(W):
    for z in range(D):
        put(x, 0, z, B("stone"))
        put(x, 1, z, B("dirt"))
        put(x, 2, z, B("grass_block", snowy=False))
# Estanque de agua y piscina de lava
for x in range(2, 8):
    for z in range(14, 21):
        put(x, 2, z, m.water_source())
for x in range(17, 21):
    for z in range(17, 21):
        put(x, 2, z, B("lava", level=0))
# Casa: piso de tablones, paredes de piedra labrada, troncos en esquinas, ventanas de cristal
x0, z0, x1, z1 = 9, 4, 17, 12
for x in range(x0, x1 + 1):
    for z in range(z0, z1 + 1):
        put(x, 2, z, B("oak_planks"))
        for y in range(3, 7):
            edge = x in (x0, x1) or z in (z0, z1)
            if not edge:
                continue
            corner = x in (x0, x1) and z in (z0, z1)
            if corner:
                put(x, y, z, B("oak_log", axis="y"))
            elif y in (4, 5) and (x - x0) % 3 == 2:
                put(x, y, z, B("glass"))
            elif y in (4, 5) and (z - z0) % 3 == 2:
                put(x, y, z, B("light_blue_stained_glass"))
            else:
                put(x, y, z, B("stone_bricks"))
        put(x, 7, z, B("dark_oak_planks"))
# Puerta (hueco) y luz interior
put((x0 + x1) // 2, 3, z0, B("air")); put((x0 + x1) // 2, 4, z0, B("air"))
put(13, 6, 8, B("glowstone"))
put(11, 3, 10, B("lantern", hanging=False))
put(15, 3, 6, B("sea_lantern"))
# Árbol con hojas (alpha test + tinte)
for y in range(3, 9):
    put(4, y, 6, B("oak_log", axis="y"))
for dx in range(-2, 3):
    for dz in range(-2, 3):
        for y in (7, 8):
            if (dx, dz) != (0, 0) or y == 8:
                put(4 + dx, y, 6 + dz, B("oak_leaves", persistent=True))
for dx in range(-1, 2):
    for dz in range(-1, 2):
        put(4 + dx, 9, 6 + dz, B("oak_leaves", persistent=True))
# Vegetación
for _ in range(40):
    x, z = random.randrange(W), random.randrange(D)
    if (x0 <= x <= x1 and z0 <= z <= z1) or (2 <= x < 8 and 14 <= z < 21) or (17 <= x < 21 and 17 <= z < 21):
        continue
    put(x, 3, z, B(random.choice(["short_grass", "poppy", "dandelion", "short_grass", "fern"])))
# Faroles exteriores
for (x, z) in ((8, 3), (18, 3)):
    put(x, 3, z, B("cobblestone_wall")); put(x, 4, z, B("lantern", hanging=False))
s.save(out)
print("wrote", out)
