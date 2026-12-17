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

// Escribe la zona elegida como .schem (gzip, Sponge v3). Devuelve el nº de bloques no-aire.
bool exportWorldZone(const std::string& zipPath, const WorldSelection& sel, const std::string& outSchem,
                     const std::function<void(const std::string&)>& log, size_t& blockCount, std::string& error);

}  // namespace mcrt
