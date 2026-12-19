#pragma once
// Conversión asíncrona a GLB, seguida de la carga del GLB, en un hilo de fondo:
//  - .schem/.schematic/.litematic/.nbt -> mcschemora.exe (CLI nativo de Rust, sin Python)
//  - mundo .zip -> zona recortada a .schem (lector Anvil en C++) -> mcschemora.exe
// La subida a GPU la hace la app.
#include "convert/AnvilWorld.h"
#include "convert/TopDownMap.h"
#include "scene/SceneData.h"

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace mcrt {

class Converter {
public:
  enum class Result { None, Ready, Failed };

  Converter();
  ~Converter();

  // exeDir: carpeta con mcschemora(.exe). offline: usar solo la caché de mcschemora.
  void configure(const std::string& exeDir, bool offline);
  void startSchematic(const std::string& path);
  // Recorta el schematic a 'zone' (coordenadas locales) y convierte el recorte; el original si la zona
  // cubre todas sus columnas con bloques.
  void startSchematicZone(const std::string& path, const BlockRect& zone);
  void startWorld(const std::string& zipPath, const WorldSelection& sel);
  void startGlb(const std::string& glbPath);
  // Vuelve a cargar los GLB de la última escena (sin convertir): p.ej. al cambiar de texture pack
  bool canReload() const;
  void startReload();
  bool busy() const { return busy_; }

  // Texture pack que se aplica al cargar cada escena ("" = vanilla). Ver ResourcePack.h.
  void setTexturePack(const std::string& path, int maxRes);

  // Llamar cada frame desde el hilo principal. reload = la escena es la misma recargada (startReload).
  Result poll(SceneData& out, std::string& message, bool* reload = nullptr);
  std::string log() const;
  std::string stage() const;

  WorldInfo queryWorld(const std::string& zipPath) { return readWorldInfo(zipPath); }
  static std::string cacheDir();
  // Archivo en cacheDir() para 'input' + 'extra': cambia si cambia la fecha de modificación de 'input'.
  static std::string cachePath(const std::string& input, const std::string& extra, const char* ext);
  std::string mcschemoraPath() const;
  // Línea de comandos exacta de mcschemora para convertir 'in' en 'out' (para el log)
  std::vector<std::string> renderCommand(const std::string& in, const std::string& out) const;

  // Síncrono: produce los GLB (sin cargarlos). Lo usan los hilos de fondo y --convert.
  // Un mundo grande da un GLB por baldosa (ver exportWorldTiles), convertidas en paralelo.
  bool schematicToGlb(const std::string& in, std::vector<std::string>& glbs, std::string& err);
  bool worldToGlb(const std::string& zip, const WorldSelection& sel, std::vector<std::string>& glbs, std::string& err);

private:
  using Producer = std::function<bool(std::vector<std::string>& glbs, std::string& err)>;
  void runJob(Producer produce, bool reload = false);
  bool runMcschemora(const std::string& in, const std::string& out, std::string& err);
  void appendLog(const std::string& s);
  void setStage(const std::string& s);

  std::string exeDir_;
  bool offline_ = false;
  std::atomic<bool> busy_{false};
  std::thread worker_;
  mutable std::mutex mutex_;
  std::string log_, stage_;
  Result pending_ = Result::None;
  std::string pendingMessage_;
  std::unique_ptr<SceneData> pendingScene_;
  bool pendingReload_ = false;
  std::vector<std::string> lastGlbs_;  // GLB de la última escena cargada bien
  std::string packPath_;
  int packMaxRes_ = 128;
};

}  // namespace mcrt
