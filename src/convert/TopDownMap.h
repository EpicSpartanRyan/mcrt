#pragma once
// Selector de zona: mapa 2D desde arriba de un schematic o de un mundo, para elegir qué parte
// convertir. El mapa lo pinta mcschemora (render PNG con la cámara cenital, texturas reales):
//  - schematic: se normaliza a Sponge v3 con "mcschemora convert" y se renderiza entero;
//  - mundo .zip: la superficie de cada región .mca (bloque más alto por columna) se escribe como un
//    .schem de 512x1x512 y se renderiza aparte, en paralelo; el mapa se va completando por regiones.
// Todo queda en la caché de conversión, así que reabrir el mismo archivo es inmediato.
#include "convert/AnvilWorld.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace mcrt {

// Rectángulo de columnas de bloques [x0,x1]x[z0,z1], inclusivo.
struct BlockRect {
  int x0 = 0, z0 = 0, x1 = -1, z1 = -1;
  bool empty() const { return x1 < x0 || z1 < z0; }
  int  width() const { return x1 - x0 + 1; }
  int  length() const { return z1 - z0 + 1; }
  bool contains(const BlockRect& o) const { return o.x0 >= x0 && o.x1 <= x1 && o.z0 >= z0 && o.z1 <= z1; }
  bool operator==(const BlockRect& o) const { return x0 == o.x0 && z0 == o.z0 && x1 == o.x1 && z1 == o.z1; }
};
BlockRect intersect(const BlockRect& a, const BlockRect& b);

// Mapa RGBA (sin premultiplicar; alfa 0 = sin datos). El píxel (px, py) cubre los bloques desde
// (originX + px / pxPerBlock, originZ + py / pxPerBlock).
struct MapImage {
  int                  width = 0, height = 0;
  double               pxPerBlock = 1.0;
  int                  originX = 0, originZ = 0;
  std::vector<uint8_t> rgba;
};

// Encuadre de "mcschemora render --elevation 90 --azimuth 0", medido con mcschemora 0.3.1 sobre 24x12,
// 10x40 y 24x24 (error < 0.5 px): proyección ortográfica, +X a la derecha, +Z hacia abajo; la caja XZ de
// los bloques no-aire ('occupied') ocupa el 90% del lado mayor de la imagen cuadrada, centrada.
constexpr double kTopDownFill = 0.9;
int  topDownRenderSize(int occupiedMaxSide, double pxPerBlock);  // lado del PNG a pedir
void blitTopDown(const uint8_t* rgba, int size, const BlockRect& occupied, MapImage& dst);

// Píxeles por bloque del mapa de un schematic: entero hasta 8 mientras quepa en 2048 px.
double schematicMapScale(int occupiedMaxSide);
// Píxeles por bloque del mapa de un mundo: 2 si cabe en 4096 px, si no lo que quepa.
double worldMapScale(int spanBlocks);

struct SchematicMap {
  std::string normalized;                  // .schem Sponge v3 que escribió mcschemora (en la caché)
  int         width = 0, height = 0, length = 0;
  BlockRect   occupied;                    // columnas con algún bloque, coordenadas locales
  bool        lossy = false;               // mcschemora necesitó --allow-loss para convertirlo
};

// Recorta un .schem Sponge v3 a las columnas de 'r' (coordenadas locales, toda la altura), con sus
// entidades de bloque y entidades. Los biomas se recortan igual que los bloques.
bool cropSchem(const std::string& in, const BlockRect& r, const std::string& out, std::string& error);
// PARA CLAUDE (schematics gigantes, 2026-12-21): mcschemora rechaza archivos de mas de
// 16 777 216 celdas (y su lector NBT, arrays de mas de 100M). Un .schem Sponge v3 ya es el
// formato normalizado, asi que no pasa por "convert"; y todo lo que se le entrega a mcschemora
// (render del mapa y conversion a GLB) va en baldosas por debajo de este limite, como los mundos.
constexpr int64_t kMcschemoraMaxCells = 16'000'000;
// Dimensiones si 'path' ya es Sponge v3 legible aqui; false en cualquier otro formato.
bool schematicDims(const std::string& path, int& w, int& h, int& l);
// PARA CLAUDE (baldosas vacias, 2026-12-21): una baldosa de un schematic gigante puede ser
// todo aire (clipboard.schem: 1 de 9; clipboard (1).schem: 4 de 8) y mcschemora la rechaza
// con "no visible geometry", abortando la carga entera. Se detecta antes de convertir.
bool schematicHasBlocks(const std::string& path);  // algun bloque no-aire; false si no se lee

struct McschemoraTool {
  std::string exe;
  bool        offline = false;
};

// Síncronos (los usan MapBuilder, la app y --map/--zone). 'log' recibe líneas de progreso; puede ser vacío.
using LogFn = std::function<void(const std::string&)>;
// Cualquier formato de schematic -> Sponge v3 en la caché (mcschemora convert) + columnas ocupadas.
bool normalizeSchematic(const McschemoraTool& tool, const std::string& path, SchematicMap& info, const LogFn& log,
                        std::string& error);
// Archivo a convertir para la zona 'r' (coordenadas locales): el original si 'r' cubre todas las columnas
// ocupadas; si no, un recorte en la caché.
bool schematicZoneFile(const McschemoraTool& tool, const std::string& path, const BlockRect& r, std::string& out,
                       const LogFn& log, std::string& error);
bool buildSchematicMap(const McschemoraTool& tool, const std::string& path, MapImage& map, SchematicMap& info,
                       const LogFn& log, std::string& error);

struct WorldMapProgress {
  int         done = 0, total = 0, failed = 0;
  BlockRect   bounds;     // bloques que cubren las regiones de la dimensión (tamaño del mapa)
  BlockRect   painted;    // columnas con bloques de las regiones ya pintadas (vacío al empezar)
  std::string warning;    // primera región que no se pudo pintar
};
// Pinta en 'map' (protegido por 'mapMutex') la superficie de cada región; 'onProgress' tras cada una.
bool buildWorldMap(const McschemoraTool& tool, const std::string& zip, const std::string& dimension, MapImage& map,
                   std::mutex& mapMutex, const std::function<void(const WorldMapProgress&)>& onProgress,
                   const std::atomic<bool>& cancel, const LogFn& log, std::string& error);

// Construye el mapa en un hilo de fondo; la app lo consulta cada frame.
class MapBuilder {
public:
  struct Status {
    bool             running = false;
    bool             isWorld = false;
    std::string      stage, error;
    SchematicMap     schematic;  // válido al terminar sin error (schematics)
    WorldMapProgress world;      // mundos
  };

  ~MapBuilder() { cancel(); }
  void   startSchematic(const McschemoraTool& tool, const std::string& path);
  void   startWorld(const McschemoraTool& tool, const std::string& zip, const std::string& dimension);
  void   cancel();  // pide parar y espera al hilo
  void   requestStop() { cancel_ = true; }  // pide parar sin esperar (al cerrar el diálogo)
  Status status() const;
  // Si el mapa cambió desde la última llamada, lo copia en 'out' y devuelve true.
  bool takeImage(MapImage& out);

private:
  void launch(bool isWorld, std::function<bool(std::string&)> job);

  std::thread       worker_;
  std::atomic<bool> cancel_{false};
  mutable std::mutex mutex_;  // status_ y la versión
  std::mutex        mapMutex_;
  MapImage          image_;
  uint64_t          version_ = 0, taken_ = 0;
  Status            status_;
};

}  // namespace mcrt
