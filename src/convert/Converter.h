#pragma once
// Conversión asíncrona .schem/.litematic/.nbt -> GLB (mcschemora) y mundo .zip -> GLB (fase 2),
// seguida de la carga del GLB, todo en un hilo de fondo. La subida a GPU la hace la app.
#include "scene/SceneData.h"

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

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
  int spawnX = 0, spawnY = 64, spawnZ = 0;
  int regionCount = 0;
  int minRegionX = 0, maxRegionX = 0, minRegionZ = 0, maxRegionZ = 0;
};

class Converter {
public:
  enum class Result { None, Ready, Failed };

  Converter();
  ~Converter();

  void configure(const std::string& toolsDir, const std::string& python, bool offline);
  void startSchematic(const std::string& path);
  void startWorld(const std::string& zipPath, const WorldSelection& sel);
  void startGlb(const std::string& glbPath);
  bool busy() const { return busy_; }

  Result poll(SceneData& out, std::string& message);  // llamar cada frame desde el hilo principal
  std::string log() const;
  std::string stage() const;

  WorldInfo queryWorld(const std::string& zipPath);    // síncrono (rápido: lee level.dat y nombres de regiones)
  static std::string cacheDir();
  // Comando exacto que se ejecuta para un .schem (para mostrar/documentar)
  std::string schematicCommand(const std::string& in, const std::string& out) const;

private:
  void runJob(std::function<bool(std::string& glb, std::string& err)> produceGlb);
  void appendLog(const std::string& s);
  void setStage(const std::string& s);

  std::string toolsDir_, python_;
  bool offline_ = false;
  std::atomic<bool> busy_{false};
  std::thread worker_;
  mutable std::mutex mutex_;
  std::string log_, stage_;
  Result pending_ = Result::None;
  std::string pendingMessage_;
  std::unique_ptr<SceneData> pendingScene_;
};

}  // namespace mcrt
