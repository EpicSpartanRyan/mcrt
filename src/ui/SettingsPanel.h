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
  float       uiMs = 0;  // vuelta del bucle (la UI va aparte del render)
  uint32_t    samples = 0, maxSamples = 0;
  uint32_t    renderW = 0, renderH = 0, outputW = 0, outputH = 0;
  std::string gpu;
  bool        hasScene = false;
  std::string scenePath;
  size_t      blocks = 0, triangles = 0, emissiveTris = 0, emissiveBlocks = 0;
  float       sceneMinY = 0.0f, sceneMaxY = 0.0f;  // altura de la escena (rango del slider del océano)
  bool        dlssCompiled = false, dlssAvailable = false, dlssActive = false;
  std::string dlssStatus;
  bool        optixCompiled = false, optixAvailable = false, optixActive = false;
  std::string optixStatus;
  bool        converting = false;
  std::string convertStage, convertLog;
  std::string message;
  std::string vramNote;   // la imagen de render se creó más pequeña / sin ReSTIR para que quepa la escena
  bool        exporting = false;
  float       exportProgress = 0.0f;
  std::string exportLabel;      // texto de la barra ("Exportando toma 2/5...")
  std::string renderStatus;     // barra de estado: "Renderizando toma X (2/5)" o "Sin render en curso"
  int         shotCount = 0;    // tomas de cámara: con más de una, se exportan todas
  std::string exportCommandHint;
  std::vector<std::string> hdriNames;   // HDRI incluidos (carpeta hdri/)
  std::string hdriLoaded;               // ruta del HDRI cargado ("" = ninguno)
  bool        sharcAvailable = false;
  std::string sharcStatus;
  std::string focusStatus;   // enfoque fijo en un punto: bloque y distancia, o por qué no sigue
  std::string curveStatus;   // pipelines del mundo esférico ("sin usar", "activo" o el fallo)
  struct Pack { std::string name, path; };
  std::vector<Pack> packs;   // texture packs encontrados (texture-packs/, resourcepacks de Minecraft)
  std::string packStatus;    // resultado al aplicar el pack de la escena (o vacío si es vanilla)
  bool        packPending = false;  // el pack elegido aún no está en la escena (recargando)
};

struct UiRequests {
  bool openFile = false;
  bool exportPng = false;
  bool cancelExport = false;  // cancelar el render/exportación en curso (lote incluido)
  bool savePreset = false;
  bool savePresetAs = false;  // siempre con diálogo (elegir ruta nueva)
  bool loadPreset = false;
  bool frameScene = false;
  bool resetAccumulation = false;
  bool quickScreenshot = false;
  bool openHdri = false;
  bool openTexturePack = false;
  bool refreshTexturePacks = false;
};

void drawSettingsPanel(RenderSettings& s, Camera& cam, const UiStats& stats, UiRequests& req);

}  // namespace mcrt
