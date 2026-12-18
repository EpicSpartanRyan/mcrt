#pragma once
// Mundos Java (.zip) en formato Anvil: lectura de level.dat y de los region files (.mca)
// directamente del zip, y recorte de una zona a un schematic Sponge v3 (.schem) que luego
// convierte mcschemora. Soporta 1.18+ (sections/block_states) y 1.13-1.17 (Level/Sections).
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace mcrt {

// Zona de un mundo: rectángulo de bloques [x0,x1]x[z0,z1] (inclusivo) y rango Y.
struct WorldSelection {
  int x0 = -48, z0 = -48, x1 = 48, z1 = 48;
  int minY = -64, maxY = 320;
  std::string dimension = "overworld";  // overworld | nether | end

  // Cuadrado de lado 2*radius+1 centrado en (cx, cz): la forma de la API MCP y de --world-center/--world-radius.
  void setCenterRadius(int cx, int cz, int radius) {
    x0 = cx - radius;
    x1 = cx + radius;
    z0 = cz - radius;
    z1 = cz + radius;
  }
  int width() const { return std::abs(x1 - x0) + 1; }
  int length() const { return std::abs(z1 - z0) + 1; }
};

struct WorldInfo {
  bool ok = false;
  std::string name, version, error;
  int dataVersion = 0;
  int spawnX = 0, spawnY = 64, spawnZ = 0;
  int regionCount = 0;
  int minRegionX = 0, maxRegionX = 0, minRegionZ = 0, maxRegionZ = 0;
};

WorldInfo readWorldInfo(const std::string& zipPath);

// Una baldosa de la zona: mcschemora acepta como máximo ~16.7 M celdas por archivo, así que las
// zonas grandes se parten en columnas de side x side bloques que se convierten por separado.
struct WorldTile {
  int x0 = 0, z0 = 0, width = 0, length = 0;
  size_t blocks = 0;
  std::string schemPath;
};

int worldTileSide(int height);  // lado de baldosa para esa altura (16..512)

// Escribe un Sponge Schematic v3 (gzip). cells: índices de paleta en orden YZX, 0 = aire.
bool writeSpongeSchem(const std::string& path, const std::vector<uint32_t>& cells, int W, int H, int L, int x0, int y0,
                      int z0, const std::vector<std::string>& paletteNames, int dataVersion, size_t& bytes,
                      std::string& error);

// Superficie de una región .mca (512x512 columnas) para el mapa 2D del selector de zona.
struct RegionSurface {
  int rx = 0, rz = 0;
  std::vector<uint32_t>    cells;    // 512*512, orden z*512+x; índice de paleta, 0 = sin bloque
  std::vector<std::string> palette;  // [0] = "minecraft:air"
  size_t                   columns = 0;
};

// Lee la superficie región a región. Un lector por hilo (cada uno abre su propio zip).
class WorldSurfaceReader {
public:
  WorldSurfaceReader();
  ~WorldSurfaceReader();
  bool open(const std::string& zipPath, const std::string& dimension, std::string& error);
  std::vector<std::pair<int, int>> regions() const;  // (rx, rz) de los r.X.Z.mca de esa dimensión
  int dataVersion() const;
  // false solo ante un formato no soportado (LZ4, pre-1.13); una región ausente da 0 columnas.
  bool read(int rx, int rz, RegionSurface& out, std::string& error);

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// Escribe la zona como .schem por baldosa (gzip, Sponge v3, Offset en coordenadas de mundo);
// las baldosas sin bloques se omiten. blockCount = bloques no-aire en total.
bool exportWorldTiles(const std::string& zipPath, const WorldSelection& sel, const std::string& outPrefix,
                      const std::function<void(const std::string&)>& log, std::vector<WorldTile>& tiles,
                      size_t& blockCount, std::string& error);

}  // namespace mcrt
