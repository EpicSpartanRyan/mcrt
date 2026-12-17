#pragma once
// Panel lateral de Dear ImGui. No toca Vulkan: lee estadísticas y devuelve peticiones a la app.
#include "convert/Converter.h"
#include "scene/Camera.h"
#include "ui/Settings.h"

#include <string>
#include <vector>

namespace mcrt {

struct UiStats {
  float       frameMs = 0, traceMs = 0, optixMs = 0;
  uint32_t    samples = 0, maxSamples = 0;
  uint32_t    renderW = 0, renderH = 0, outputW = 0, outputH = 0;
  std::string gpu;
  bool        hasScene = false;
  std::string scenePath;
  size_t      blocks = 0, triangles = 0, emissiveTris = 0, emissiveBlocks = 0;
  bool        dlssCompiled = false, dlssAvailable = false, dlssActive = false;
  std::string dlssStatus;
  bool        optixCompiled = false, optixAvailable = false, optixActive = false;
  std::string optixStatus;
  bool        converting = false;
  std::string convertStage, convertLog;
  std::string message;
  bool        exporting = false;
  float       exportProgress = 0.0f;
  std::string exportCommandHint;
  std::vector<std::string> hdriNames;   // HDRI incluidos (carpeta hdri/)
  std::string hdriLoaded;               // ruta del HDRI cargado ("" = ninguno)
  bool        sharcAvailable = false;
  std::string sharcStatus;
};

struct UiRequests {
  bool openFile = false;
  bool exportPng = false;
  bool savePreset = false;
  bool loadPreset = false;
  bool frameScene = false;
  bool resetAccumulation = false;
  bool quickScreenshot = false;
  bool openHdri = false;
};

struct WorldDialog {
  bool           open = false;
  std::string    zipPath;
  WorldInfo      info;
  WorldSelection selection;
  bool           confirmed = false;
};

void drawSettingsPanel(RenderSettings& s, Camera& cam, const UiStats& stats, UiRequests& req, WorldDialog& world);

}  // namespace mcrt
