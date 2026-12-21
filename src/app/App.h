#pragma once
// Aplicación interactiva: ventana GLFW, bucle de render, input, UI y trabajos (conversión/exportación).
#include "app/FrameSetup.h"
#include "convert/Converter.h"
#include "renderer/DlssRR.h"
#include "renderer/OptixDenoiser.h"
#include "renderer/PathTracer.h"
#include "scene/Camera.h"
#include "scene/Collision.h"
#include "scene/ResourcePack.h"
#include "ui/Settings.h"
#include "ui/SettingsPanel.h"
#include "ui/Shots.h"
#include "ui/ZoneSelector.h"

#include <array>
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
  bool        fastMode = true;   // arrancar con el modo rápido (botón del rayo); --no-fast lo apaga
  std::string texturePack;       // --pack (si no, el último elegido en la UI)
  bool        hasTexturePack = false;
  int         packMaxRes = 0;    // --pack-res (0 = el de los ajustes)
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
  void readChunkTimes(int slot);  // tiempos GPU de una franja ya terminada
  void queueTraceChunk(const FrameInputs& fi, bool dlssActive, bool optixActive, uint64_t hash);
  // Sube la escena con la imagen de render liberada y después elige el tamaño de imagen que cabe
  bool uploadScene(const SceneData& scene, std::string& error);
  void planViewBudget();     // viewBudget_ según la VRAM libre (sin imagen de render creada)
  bool ensureViewTarget();   // crea view_ si hace falta; false = no cabía (se baja el presupuesto)
  void finishExport();
  // false (con el error en stats_.message) si no cabe en la VRAM: el visor sigue igual
  // passes: -1 = según settings_.exportPasses
  bool startExport(const std::string& path, uint32_t w, uint32_t h, uint32_t samples, int passes = -1);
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
  // Modo rápido (botón del rayo): vista previa fluida para buscar encuadres. Guarda los valores que
  // cambia y al salir los devuelve, salvo los que se tocaron mientras estaba activo
  struct FastMode {
    bool  on = false;
    float renderScale = 1.0f;
    int   samplesPerFrame = 10, maxBounces = 8, restirCandidates = 16, restirSpatial = 4;
    bool  dlssRR = true;
  } fast_;
  void setFastMode(bool on);

  // Enfoque en un punto del mundo y guías de composición (AppFocus.cpp)
  bool        showComposition_ = false;
  std::string focusBlock_;              // bloque del último punto fijado (se muestra mientras siga ese punto)
  glm::vec3   focusBlockPoint_{0.0f};
  void drawCompositionOverlay();        // rejilla phi + recorte 1:1 sobre el visor (detrás de los paneles)
  void updateFocusPoint();              // cada frame, antes del hash: la distancia sigue al punto fijado
  std::string blockNameAt(const PathTracer::ProbeHit& h) const;
  // Fija el enfoque en lo primero que ve la cámara (rayo estenopeico) en (u, v) de la imagen, [0, 1]^2.
  // Usa la cámara del último frame: llamar con la vista al día. false si es cielo o no hay frame.
  bool focusAtImagePoint(float u, float v, PathTracer::ProbeHit& hit, std::string& error);

  // Ajustes dentro del PNG exportado y PNG soltado en la ventana (AppExport.cpp)
  std::string sourceInput_, sourceZone_;  // archivo abierto y su zona (como en las tomas)
  std::string pendingPngMeta_;            // se aplica cuando termine de abrirse la escena del PNG
  std::string exportMetadata() const;     // "" si exportMetadata está apagado
  void openPngSettings(const std::string& path);
  bool applyPngMeta(const std::string& text, std::string& message);

  // Tomas de cámara (botón de la cámara): hasta kMaxShots por escena, con override de los ajustes
  std::vector<Shot> shots_;
  int            activeShot_ = -1;     // -1 = vista libre (los ajustes son la configuración global)
  RenderSettings globalSettings_;      // la global mientras hay una toma activa
  bool           showShots_ = false, shotsDirty_ = false;
  double         shotsSavedAt_ = 0.0;
  std::string    shotsPath_;
  RenderSettings userSettings() const;  // settings_ sin lo que baja el modo rápido
  void applyUserSettings(const RenderSettings& u);
  void activateShot(int i);
  void addShot();
  void deleteShot(int i);
  void updateShots();
  void saveShotsNow();
  // Las tomas van con el archivo original y su zona (no con el GLB de la caché, cuyo nombre cambia
  // si se edita el archivo): se fija al empezar cada conversión
  std::string shotsKey_, shotsStem_;
  void setShotsSource(const std::string& input, const std::string& zone);
  std::string shotsFileFor(const std::string& key, const std::string& stem) const;
  void shotsLeaveScene();
  void shotsEnterScene(const std::string& sourcePath);
  void drawShotsPanel();
  // Preset completo: ajustes globales + todas las tomas con sus overrides. Autoguardado cada
  // 5 minutos (<nombre>_autosave_HH_MM.json); botón de guardado arriba a la izquierda
  bool        autosave_ = true;
  bool        incrementalSave_ = true;  // Ctrl+S sobre un preset ya guardado escribe <nombre>_n.json
  bool        showSavePanel_ = false;
  double      lastAutosave_ = 0.0;
  double      lastSaveAt_ = -1.0;     // glfwGetTime() del último guardado (manual o autoguardado); -1 = nunca
  bool        lastSaveAuto_ = false;  // el último guardado fue el autoguardado
  std::string presetPath_;            // último preset guardado/cargado a mano (base del autoguardado)
  std::vector<Shot> pendingPresetShots_;  // tomas de un preset cargado antes que la escena
  int               pendingPresetActiveShot_ = -1;
  bool              pendingPresetHasShots_ = false;
  bool              pendingPresetHasPose_ = false;  // el preset traía cameraPose (o activeShot válido)
  Camera            pendingPresetPose_;
  // Deja las tomas del preset como las de la escena (reemplaza, no suma), restaura la toma
  // activa con su override y pone la cámara en la pose guardada
  void applyPresetShots(std::vector<Shot> loaded, int active, bool hasPose, const Camera& pose);
  bool savePresetTo(const std::string& path, std::string& error, bool autosave = false);
  // Atajos de teclado configurables (botón de control arriba a la izquierda): guardar preset,
  // guardar toma, modo rápido y modo de navegación Minecraft (el del muñeco). Por defecto
  // Ctrl+S, R, F y Z (F ya no encuadra: quedan Inicio y el . del teclado numérico, y el botón
  // Encuadrar). Funcionan también dentro del modo inmersivo. Se guardan en
  // %APPDATA%/mcrt/hotkeys.json
  struct Hotkey { int key = 0; bool ctrl = false, shift = false, alt = false; };  // key = ImGuiKey
  std::array<Hotkey, 4> hotkeys_{};
  bool showHotkeys_ = false;
  int  rebinding_ = -1;  // acción esperando tecla nueva (-1 = ninguna)
  void loadHotkeys();
  void saveHotkeys() const;
  // Sonidos de UI (obturador al guardar toma, escritura al guardar preset a mano; nunca en
  // el autoguardado). Botón de altavoz arriba a la izquierda; se persiste en
  // %APPDATA%/mcrt/ui_sounds.txt, encendido por defecto. No va en el preset: es de la app,
  // no de la escena ni de la toma.
  bool uiSounds_ = true;
  void loadUiSounds();
  void saveUiSounds() const;
  bool hotkeyPressed(int action) const;
  std::string hotkeyText(int action) const;
  void drawHotkeysPanel();
  bool processHotkeys();  // true si Z cambió el modo de navegación (no seguir con el ratón)
  std::string nextIncrementalPresetPath() const;  // <nombre>_n.json libre, siguiendo la secuencia
  std::string savedAgoText() const;  // "(auto)guardado hace n horas y m minutos" para el título
  bool loadPresetFrom(const std::string& path, std::string& error);
  void updateAutosave();
  void drawSavePanel();
  // Exportar todas las tomas (el botón de exportar, con más de una): una tras otra, cada una con su
  // cámara y sus ajustes; al acabar vuelve la toma y la cámara de antes
  struct ShotExportBatch {
    bool        active = false;
    std::string base;                // ruta elegida sin ".png"
    std::vector<size_t> queue;       // índices de tomas elegidas en el popup, en orden
    size_t      next = 0;            // posición en queue de la siguiente
    int         current = -1;        // índice de la toma renderizándose ahora (-1 = ninguna)
    size_t      done = 0;            // tomas terminadas (bien o mal) de la cola
    bool        cancelled = false;
    std::vector<std::string> failed;
    int         prevShot = -1;
    Camera      prevCamera;
    uint32_t    w = 0, h = 0, samples = 0;
  } shotBatch_;
  void startShotExportBatch(const std::string& path, uint32_t w, uint32_t h, uint32_t samples,
                            const std::vector<size_t>& queue);
  void continueShotExportBatch();
  // Popup previo al lote (más de una toma): lista con todas seleccionadas; clic sostenido y
  // arrastrar pinta la selección (el modo es el contrario de la primera fila tocada).
  struct ShotPicker {
    bool open = false;
    std::vector<char> selected;
    bool painting = false;
    bool paintValue = false;
    uint32_t w = 0, h = 0, samples = 0;
  } shotPicker_;
  void drawShotPickerPopup();
  std::vector<size_t> pendingBatchQueue_;  // confirmado en el popup: processUiRequests pide ruta y arranca
  // Cancelar render: para la exportación actual y el lote, conservando lo ya exportado
  void cancelExport();
  void abortExport();  // libera el target de la exportación cancelada (tras la última franja)
  bool        mcpEnabled_ = true;
  uint64_t    convertSerial_ = 0;     // +1 cada vez que termina una conversión (bien o mal)
  bool        lastConvertOk_ = false;
  std::string lastConvertMsg_;

  AppOptions      opts_;
  GLFWwindow*     window_ = nullptr;
  VulkanContext   ctx_;
  VkSurfaceKHR    surface_ = VK_NULL_HANDLE;
  Swapchain       swap_;
  VkCommandBuffer cmdPresent_ = VK_NULL_HANDLE;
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
  uint32_t  viewFramesShown_ = 0;  // frames de la vista presentados desde el último reinicio
  bool      dlssWasActive_ = false;

  // Input
  double    lastX_ = 0, lastY_ = 0, pressX_ = 0, pressY_ = 0;
  bool      dragging_ = false, leftDown_ = false;
  bool      pickRequested_ = false;   // clic sin arrastrar: enfocar ese punto (al empezar el frame)
  float     pickU_ = 0.0f, pickV_ = 0.0f;  // en [0, 1] de la imagen
  float     scrollAccum_ = 0.0f;
  // Navegación como Blender (Turntable, Dolly con zoom al cursor, Smooth View, Walk)
  bool      mmbDown_ = false, graveDown_ = false;
  bool      ctrlDown_ = false;
  double    wasdBlockUntil_ = -1.0;  // tras pulsar Ctrl, WASD no mueve durante 2 s (Ctrl+S no retrocede)
  bool      wasdDown_[4] = {};       // W, A, S, D en el frame anterior
  bool      wasdSuppressed_[4] = {}; // tecla pulsada con Ctrl: no mueve hasta soltarla
  int       mmbMode_ = 0;            // 0 orbitar, 1 desplazar (Shift), 2 dolly (Ctrl)
  glm::vec3 dollyPoint_{0.0f};       // punto hacia el que acerca el dolly de Ctrl+central
  struct CameraAnim {                // Smooth View: transición animada a una vista
    bool   active = false;
    Camera from, to;
    double t0 = 0.0;
  } camAnim_;
  struct WalkMode {                  // Walk (Shift+`): mirar con el ratón, WASD/QE moverse
    bool   active = false;
    Camera saved;                    // para cancelar
    float  speed = 1.0f;             // multiplicador (rueda)
    bool   minecraft = false;        // modo Minecraft (botón del muñeco): sale con Esc/Win
  } walk_;
  VoxelCollider collider_;           // colisiones del modo Minecraft (se construye al cargar la escena)
  PlayerState   player_;
  bool          spaceDown_ = false;
  double        lastSpacePress_ = -1.0;  // doble Espacio: volar <-> caminar
  // Bajada del mundo esférico en p con el centro en 'center' (0 si plano)
  float         curveDropAt(const glm::vec3& p, const glm::vec3& center) const;
  void startCameraAnim(const Camera& to);
  void updateCameraAnim();
  glm::vec3 cursorOnPivotPlane(double x, double y, int ww, int wh) const;
  void zoomAt(float steps, const glm::vec3& p);
  void setWalk(bool on, bool cancel, bool minecraft = false);

  // Exportación PNG progresiva
  struct ExportJob {
    bool         active = false;
    RenderTarget target;
    uint32_t     samplesDone = 0, total = 0;
    std::string  path;
    std::string  restirNote;        // qué hizo con ReSTIR (planExportMemory)
    uint64_t     vramBefore = 0;    // uso de VRAM del proceso antes de crear el target
    uint64_t     vramEstimate = 0;
    bool         cancelled = false;  // cancelado por el usuario: no arrancar más frames
    std::string  passNote;          // por qué no hay PSD (vacío = se pidió y hay pases)
    std::string  psdPath;           // PSD escrito en la última exportación (vacío = ninguno)
    double       traceGpuMs = 0, preGpuMs = 0;  // nerd statistics: timestamps acumulados
    double       startWall = 0;                 // glfwGetTime al arrancar
    // PARA CLAUDE (2026-12-21, Bryan): con pases + DOF la exportacion va en DOS fases con los
    // mismos spp: fase 0 trace fisico con lente (PNG/JPG identico a la preview y capa "DOF
    // final" del PSD/EXR), fase 1 trace estenopeico (pases nitidos). El blur compuesto en CPU
    // se veia feo; cuesta el doble de trace, es el precio de que el PNG sea la preview.
    bool               twoPhase = false;
    int                phase = 0;
    std::vector<float> finalLinear;  // lineal fisico capturado en la fase 0 (w*h*3)
    std::string        pngMessage;   // mensaje del PNG de la fase 0, para el mensaje final
  } export_;
  UiStats::Nerd lastExportNerd_;  // último render exportado (nerd statistics)
  std::vector<Buffer> vramBallast_;  // pruebas: MCRT_VRAM_BALLAST_MB
  std::string pendingQuickShot_;
  std::vector<std::string> hdriNames_;
  std::string loadedHdri_;
  // Texture pack: el de la escena cargada (lo que se pidió al cargarla) y su resultado
  std::vector<PackEntry> packs_;
  std::string scenePack_;
  int scenePackRes_ = 0;
  std::string packStatus_;
  std::string savedPack_;        // el último guardado en %APPDATA%/mcrt/texture_pack.txt
  void updateTexturePack();      // cada frame: pack del converter, recarga si cambió y se recuerda
  static std::string loadLastTexturePack();
  std::string packReloadRequest_;
  bool        autoExportStarted_ = false;

  // Frame de trazado repartido en franjas de filas: cada vuelta del bucle presenta (con la UI) lo
  // que dejó la franja anterior y encola la siguiente, de ~kSliceBudgetMs de GPU. La UI no espera al
  // frame entero y la GPU trabaja en la franja mientras la CPU prepara la vuelta siguiente.
  static constexpr float kSliceBudgetMs = 14.0f;
  // PARA CLAUDE (2026-12-20, pedido de Bryan: cero píxeles afectados): en exportación la franja
  // es de 64 ms, no 14. Cada vuelta del bucle presenta (FIFO/vsync + UI) y eso costaba ~7.5 ms
  // de GPU parada por vuelta: 48.6 s de resto en su exportación de 163.8 s. Con franjas 4.6x
  // más largas hay 4.6x menos vueltas y el resto cae a ~11 s. La partición en filas no cambia
  // ningún píxel: cada píxel acumula las mismas muestras con la misma semilla, solo cambia qué
  // filas van en cada dispatch. Cancelar sigue respondiendo en <100 ms (se mira entre franjas).
  static constexpr float kExportSliceBudgetMs = 64.0f;
  struct TraceSlices {               // frame en curso (el que reciben las franjas)
    bool      active = false;
    bool      exportJob = false;     // frame de la exportación PNG (si no, de la vista)
    uint32_t  nextRow = 0;
    uint32_t  exportBatch = 0;       // muestras que suma el frame de exportación
    uint64_t  viewGen = 0;           // imagen de render con la que empezó
    bool      dlss = false, dlssReset = false;
    Camera    cam;
    float     aspect = 1.0f;
    glm::vec2 jitter{0.0f};
  } slices_;
  struct ChunkInfo {                 // lo que lleva cada buffer de comandos de franja (para medirla)
    uint32_t rows = 0;
    bool     begin = false, exportJob = false, endsFrame = false;
  } chunkInfo_[2];
  float      viewGpuAcc_ = 0.0f;      // GPU sumada del frame de la vista que se está midiendo
  struct FinishedView {              // frame de la vista que terminó en la franja encolada
    bool      pending = false;
    bool      dlss = false, dlssReset = false, optixDue = false;
    uint64_t  viewGen = 0;
    Camera    cam;
    float     aspect = 1.0f;
    glm::vec2 jitter{0.0f};
  } finished_;
  VkCommandBuffer cmdTraceSlot_[2] = {};
  int        traceSlot_ = 0;          // buffer de la franja encolada (el otro ya terminó)
  bool       chunkQueued_ = false;
  bool       presentReadsTrace_ = true;  // la última presentación leyó lo trazado (post, DLSS)
  float      rowMsView_ = 0.0f, rowMsExport_ = 0.0f;  // ms de GPU por fila (medido)
  float      preMsView_ = 0.0f;                       // ms de GPU de los pases previos de un frame de la vista
  uint64_t   viewGen_ = 0;                            // ++ cada vez que se recrea la imagen de render
  PostSource lastSrc_ = PostSource::Accumulated;      // de dónde salió la última imagen mostrada
  gpu::PostParams  lastPost_{};
  gpu::BloomParams lastBloom_{};
  double     lastViewFrameTime_ = 0.0;

  // Tiempos
  double lastTime_ = 0;
  float  frameMs_ = 0;    // vuelta del bucle (UI)
  float  renderMs_ = 0;   // entre frames de render terminados
  int    frameCounter_ = 0;  // frames con la imagen al día (terminados o sin nada que trazar)
};

}  // namespace mcrt
