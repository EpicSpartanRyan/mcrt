#pragma once
// Aplicación interactiva: ventana GLFW, bucle de render, input, UI y trabajos (conversión/exportación).
#include "convert/Converter.h"
#include "renderer/DlssRR.h"
#include "renderer/OptixDenoiser.h"
#include "renderer/PathTracer.h"
#include "scene/Camera.h"
#include "ui/Settings.h"
#include "ui/SettingsPanel.h"
#include "ui/ZoneSelector.h"

#include <memory>
#include <string>

struct GLFWwindow;

namespace mcrt { class McpServer; }

namespace mcrt {

struct AppOptions {
  std::string inputFile;      // abrir al iniciar
  std::string presetFile;
  bool        validation = false;
  bool        vsync = true;
  int         width = 1600, height = 900;
  // Automatización (pruebas): capturar la ventana tras N frames y salir
  std::string autoScreenshot;
  int         autoFrames = 0;
  std::string autoExport;      // exportar PNG (ruta de la UI) en cuanto haya escena
  std::string autoSavePreset;  // guardar preset (ruta de la UI) al salir
  // Servidor MCP para agentes de IA (http://127.0.0.1:<puerto>/mcp)
  bool        mcp = true;
  int         mcpPort = 47800;
};

class App {
public:
  App();
  ~App();
  int run(const AppOptions& opts);

  void onDrop(const std::string& path);
  void onScroll(double dy);

private:
  bool initWindowAndVulkan(std::string& error);
  void initImGui();
  void shutdown();
  bool recreateSwapchain();
  // pickZone: schematics con el selector de zona (arrastrar, diálogo de abrir). Los mundos .zip siempre lo abren.
  void openFile(const std::string& path, bool pickZone = true);
  void openZoneSelector(ZoneSelector::Kind kind, const std::string& path);
  void updateZoneMap();       // estado y textura del mapa del selector (inicio de cada frame)
  void handleZoneResult();    // tras ImGui::Render: convertir la zona elegida
  void releaseMapTexture();   // espera a la GPU: solo al principio del frame o al cerrar
  void handleInput(float dt);
  void processUiRequests();
  void renderFrame();
  // Sube la escena con la imagen de render liberada y después elige el tamaño de imagen que cabe
  bool uploadScene(const SceneData& scene, std::string& error);
  void planViewBudget();     // viewBudget_ según la VRAM libre (sin imagen de render creada)
  bool ensureViewTarget();   // crea view_ si hace falta; false = no cabía (se baja el presupuesto)
  void finishExport();
  // false (con el error en stats_.message) si no cabe en la VRAM: el visor sigue igual
  bool startExport(const std::string& path, uint32_t w, uint32_t h, uint32_t samples);
  void resetAccumulation() { needReset_ = true; }
  void updateEnvironment();   // carga/descarga el HDRI si cambió la selección

  // Agentes de IA (AppMcp.cpp)
  void startMcp();
  void registerMcpTools();
  void drawAiButtonAndPanel();
  std::string agentPrompt() const;
  std::string mcpClientConfig(bool stdio) const;
  std::unique_ptr<McpServer> mcp_;
  std::string mcpStatus_;
  bool        showAiPanel_ = false;
  bool        mcpEnabled_ = true;
  uint64_t    convertSerial_ = 0;     // +1 cada vez que termina una conversión (bien o mal)
  bool        lastConvertOk_ = false;
  std::string lastConvertMsg_;

  AppOptions      opts_;
  GLFWwindow*     window_ = nullptr;
  VulkanContext   ctx_;
  VkSurfaceKHR    surface_ = VK_NULL_HANDLE;
  Swapchain       swap_;
  VkCommandBuffer cmdTrace_ = VK_NULL_HANDLE, cmdPresent_ = VK_NULL_HANDLE;
  VkFence         frameFence_ = VK_NULL_HANDLE;
  VkSemaphore     acquireSem_ = VK_NULL_HANDLE;
  bool            swapDirty_ = false;
  bool            showUi_ = true;   // Tab oculta/muestra el panel

  PathTracer      tracer_;
  RenderTarget    view_;
  DlssRR          dlss_;
  OptixDenoiser   optix_;
  Converter       converter_;
  Camera          camera_;
  RenderSettings  settings_;
  UiRequests      requests_;
  UiStats         stats_;
  // Tamaño de la imagen de render que cabe junto a la escena (ver planViewBudget)
  struct ViewBudget {
    float        maxScale = 1.0f;
    RestirMemory restir = RestirMemory::Full;
    std::string  note;
  } viewBudget_;
  // Selector de zona (mapa 2D desde arriba)
  ZoneSelector    zone_;
  MapBuilder      mapBuilder_;
  bool            zoneActive_ = false;        // diálogo abierto: seguir el estado del mapa
  bool            pendingMapRelease_ = false; // liberar la textura al empezar el siguiente frame
  Image           mapTex_;
  VkSampler       mapSampler_ = VK_NULL_HANDLE;
  VkDescriptorSet mapSet_ = VK_NULL_HANDLE;
  MapImage        mapCpu_;
  double          mapUploadTime_ = 0.0;

  // Estado de acumulación / denoise
  uint64_t  lastHash_ = 0;
  Camera    lastCamera_;
  bool      needReset_ = true;
  glm::mat4 prevViewProj_{1.0f};
  bool      optixValid_ = false;
  uint32_t  optixLastSamples_ = 0;
  bool      dlssWasActive_ = false;

  // Input
  double    lastX_ = 0, lastY_ = 0, pressX_ = 0, pressY_ = 0;
  bool      dragging_ = false, leftDown_ = false;
  bool      pickRequested_ = false, pickPending_ = false;
  uint32_t  pickX_ = 0, pickY_ = 0;
  float     scrollAccum_ = 0.0f;

  // Exportación PNG progresiva
  struct ExportJob {
    bool         active = false;
    RenderTarget target;
    uint32_t     samplesDone = 0, total = 0;
    std::string  path;
    std::string  restirNote;        // qué hizo con ReSTIR (planExportMemory)
    uint64_t     vramBefore = 0;    // uso de VRAM del proceso antes de crear el target
    uint64_t     vramEstimate = 0;
  } export_;
  std::vector<Buffer> vramBallast_;  // pruebas: MCRT_VRAM_BALLAST_MB
  std::string pendingQuickShot_;
  std::vector<std::string> hdriNames_;
  std::string loadedHdri_;
  bool        autoExportStarted_ = false;

  // Tiempos
  double lastTime_ = 0;
  float  frameMs_ = 0;
  int    frameCounter_ = 0;
};

}  // namespace mcrt
