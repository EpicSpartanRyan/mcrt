#pragma once
// Mundos Java (.zip) en formato Anvil: lectura de level.dat y de los region files (.mca)
// directamente del zip, y recorte de una zona a un schematic Sponge v3 (.schem) que luego
// convierte mcschemora. Soporta 1.18+ (sections/block_states) y 1.13-1.17 (Level/Sections).
#include <functional>
#include <string>

namespace mcrt {

struct WorldSelection {
  int centerX = 0, centerZ = 0;
  int radius = 48;        // bloques alrededor del centro
  int minY = -64, maxY = 320;
  std::string dimension = "overworld";  // overworld | nether | end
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

// Escribe la zona como .schem por baldosa (gzip, Sponge v3, Offset en coordenadas de mundo);
// las baldosas sin bloques se omiten. blockCount = bloques no-aire en total.
bool exportWorldTiles(const std::string& zipPath, const WorldSelection& sel, const std::string& outPrefix,
                      const std::function<void(const std::string&)>& log, std::vector<WorldTile>& tiles,
                      size_t& blockCount, std::string& error);

}  // namespace mcrt
