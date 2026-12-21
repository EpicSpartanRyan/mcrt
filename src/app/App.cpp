#include "app/App.h"

#include "app/FileDialog.h"
#include "app/FrameSetup.h"
#include "convert/Process.h"
#include "renderer/ImageExport.h"
#include "app/AppPaths.h"
#include "app/LookBake.h"
#include "app/UiSounds.h"
#include "app/PassExport.h"
#include "mcp/McpServer.h"
#include "scene/Environment.h"

#define GLFW_INCLUDE_NONE
#define GLFW_INCLUDE_VULKAN
#include <GLFW/glfw3.h>
#include <imgui.h>
#include <imgui_impl_glfw.h>
#include <imgui_impl_vulkan.h>
#include <json.hpp>
#include <stb_image_write.h>

#include <algorithm>
#include <cmath>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <vector>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace fs = std::filesystem;

namespace mcrt {

std::string lowerExt(const std::string& path) {
  std::string e = pathToUtf8(u8path(path).extension());
  std::transform(e.begin(), e.end(), e.begin(), [](unsigned char c) { return char(std::tolower(c)); });
  return e;
}
// Carpeta para capturas: Imágenes\mcrt (la carpeta del .exe puede ser de solo lectura si está instalado)
std::string picturesDir() {
#ifdef _WIN32
  const char* home = std::getenv("USERPROFILE");
#else
  const char* home = std::getenv("HOME");
#endif
  fs::path p = home ? u8path(home) / "Pictures" / "mcrt" : fs::temp_directory_path() / "mcrt";
  std::error_code ec;
  fs::create_directories(p, ec);
  return pathToUtf8(p);
}
std::string timestampName(const char* prefix) {
  std::time_t t = std::time(nullptr);
  char buf[64];
  std::strftime(buf, sizeof(buf), "%Y%m%d_%H%M%S", std::localtime(&t));
  return std::string(prefix) + buf + ".png";
}


namespace {
// PARA CLAUDE: nivel de blanco SDR de Windows (slider "SDR content brightness").
// DWM escala el contenido SDR por W/80 en luz lineal al componer sobre una pantalla
// HDR; la preview Vulkan (independent flip/MPO) se salta esa composicion, asi que el
// slider movia el visor del PNG y no la preview. A slider 25%, W=180 nits (80+4*25), preview y PNG se
// veian identicos: la ganancia fija de la preview equivale a ese punto, asi que el
// factor neutro es W/180, no W/80. Devolvemos W/180 para aplicarlo
// en post.comp solo en la preview (la exportacion va con escala 1, como el PNG).
// DISPLAYCONFIG_SDR_WHITE_LEVEL: SDRWhiteLevel viene en milesimas de 80 nits
// (1000 = 80 nits, 2000 = 160). Se consulta como mucho 2 veces por segundo y se
// loguea al cambiar, para verificar contra el slider.
float sdrWhiteNits() {
#ifndef _WIN32
  return 180.0f;
#else
  static float cached = 180.0f;  // nits; neutro historico a slider 25%
  static std::chrono::steady_clock::time_point last{};
  const auto now = std::chrono::steady_clock::now();
  if (now - last < std::chrono::milliseconds(500)) return cached;
  last = now;
  UINT32 pathCount = 0, modeCount = 0;
  if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) != ERROR_SUCCESS)
    return cached;
  std::vector<DISPLAYCONFIG_PATH_INFO> paths(pathCount);
  std::vector<DISPLAYCONFIG_MODE_INFO> modes(modeCount);
  if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(), &modeCount, modes.data(),
                         nullptr) != ERROR_SUCCESS)
    return cached;
  for (UINT32 i = 0; i < pathCount; ++i) {
    DISPLAYCONFIG_SDR_WHITE_LEVEL wl{};
    wl.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL;
    wl.header.size = sizeof(wl);
    wl.header.adapterId = paths[i].targetInfo.adapterId;
    wl.header.id = paths[i].targetInfo.id;
    if (DisplayConfigGetDeviceInfo(&wl.header) == ERROR_SUCCESS && wl.SDRWhiteLevel > 0) {
      const float nits = float(wl.SDRWhiteLevel) * 80.0f / 1000.0f;
      if (nits != cached)
        std::printf("[preview] nivel de blanco SDR: %.0f nits (escala SDR x%.3f, scRGB x%.3f)\n",
                    nits, nits / 180.0f, nits / 80.0f);
      cached = nits;
      return cached;
    }
  }
  return cached;
#endif
}
// PARA CLAUDE: escala de preview segun swapchain. scRGB: negativa = salida lineal
// lin*(W/80) en post.comp (1.0 scRGB = 80 nits, PNG compuesto = W nits a codigo 1).
// SDR 8 bits (fallback): W/180 gamma, como antes.
float previewWhiteScale(bool scRgb) {
  const float w = sdrWhiteNits();
  return scRgb ? -(w / 80.0f) : (w / 180.0f);
}
}  // namespace

namespace {
void checkVk(VkResult r) {
  if (r != VK_SUCCESS) std::fprintf(stderr, "[imgui] VkResult %d\n", int(r));
}
}  // namespace

// ---------------------------------------------------------------------------------------------
App::App() = default;
App::~App() = default;

int App::run(const AppOptions& opts) {
  opts_ = opts;
  std::string error;
  if (!initWindowAndVulkan(error)) {
    std::fprintf(stderr, "ERROR: %s\n", error.c_str());
    shutdown();
    return 1;
  }
  initImGui();
  loadHotkeys();
  loadUiSounds();
  settings_.texturePack = savedPack_ = loadLastTexturePack();  // el último elegido (un preset puede traer otro)
  if (!opts.presetFile.empty()) {
    if (!loadPresetFrom(opts.presetFile, error)) std::fprintf(stderr, "%s\n", error.c_str());
  }
  if (opts.hasTexturePack) settings_.texturePack = opts.texturePack == "vanilla" ? std::string() : opts.texturePack;
  if (opts.packMaxRes > 0) settings_.packMaxRes = std::clamp(opts.packMaxRes, 16, 256);
  packs_ = findTexturePacks(executableDir());
  converter_.configure(executableDir(), settings_.offlineConversion);
  converter_.setTexturePack(settings_.texturePack, settings_.packMaxRes);
  for (auto& [name, path] : bundledEnvironments(executableDir())) hdriNames_.push_back(name);
  if (!opts.inputFile.empty()) openFile(opts.inputFile, false);  // schematic directo; un .zip abre el selector
  mcpEnabled_ = opts.mcp;
  startMcp();
  if (opts.fastMode) setFastMode(true);

  lastTime_ = glfwGetTime();
  while (!glfwWindowShouldClose(window_)) {
    glfwPollEvents();
    if (mcp_) mcp_->pump();  // peticiones de agentes (hilo principal)
    double now = glfwGetTime();
    float dt = float(now - lastTime_);
    lastTime_ = now;
    frameMs_ = frameMs_ * 0.9f + dt * 1000.0f * 0.1f;

    int fbw = 0, fbh = 0;
    glfwGetFramebufferSize(window_, &fbw, &fbh);
    if (fbw == 0 || fbh == 0) {
      glfwWaitEvents();
      continue;
    }
    if (swapDirty_ || uint32_t(fbw) != swap_.extent.width || uint32_t(fbh) != swap_.extent.height) {
      if (!recreateSwapchain()) continue;
    }

    // Resultado de la conversión en segundo plano
    SceneData scene;
    std::string msg;
    bool reload = false;
    auto res = converter_.poll(scene, msg, &reload);
    std::string uploadErr;
    if (res == Converter::Result::Ready) {
      scenePack_ = scene.packRequested;
      scenePackRes_ = scene.packRequestedRes;
      packStatus_ = scene.packSummary;
    }
    if (res == Converter::Result::Ready && !uploadScene(scene, uploadErr)) {
      stats_.message = "ERROR: " + uploadErr;
      std::fprintf(stderr, "%s\n", stats_.message.c_str());
      ++convertSerial_;
      lastConvertOk_ = false;
      lastConvertMsg_ = uploadErr;
      needReset_ = true;
    } else if (res == Converter::Result::Ready && reload) {
      // Misma escena con otro texture pack: cámara, ajustes y tomas se quedan como estaban
      // El detalle (texturas, normal, especular, tamaño) va en la sección "Texture pack"
      stats_.message = scene.packSummary.rfind("ERROR", 0) == 0 ? scene.packSummary
                       : scene.packRequested.empty()          ? "Texturas vanilla"
                                                               : "Texture pack: " + texturePackName(scene.packRequested);
      needReset_ = true;
      ++convertSerial_;
      lastConvertOk_ = true;
      lastConvertMsg_ = stats_.message;
    } else if (res == Converter::Result::Ready) {
      stats_.message = msg + (scene.packSummary.rfind("ERROR", 0) == 0 ? " | " + scene.packSummary
                              : scene.packRequested.empty()          ? std::string()
                                                                      : " | pack " + texturePackName(scene.packRequested));
      shotsLeaveScene();  // antes de ajustar la escena nueva: la global queda sin overrides de tomas
      fitFogToScene(settings_, scene.boundsMin.y, scene.boundsMax.y);
      fitCloudsToScene(settings_, scene.boundsMin.y, scene.boundsMax.y);
      if (fitOceanToScene(settings_, scene.boundsMin.y, scene.boundsMax.y)) {
        char buf[96];
        std::snprintf(buf, sizeof(buf), " | océano ajustado a Y %.1f", settings_.oceanY);
        stats_.message += buf;
      }
      camera_.frameCenter(scene.boundsMin, scene.boundsMax);  // centro del mapa, altura = diagonal/16 sobre él
      settings_.focusDistance = camera_.distance;
      settings_.focusMode = 0;  // un punto fijo de la escena anterior no vale aquí (las tomas traen el suyo)
      shotsEnterScene(scene.sourcePath);
      if (pendingPresetHasShots_ || pendingPresetHasPose_) {  // preset de arranque: manda sobre la escena
        applyPresetShots(std::move(pendingPresetShots_), pendingPresetActiveShot_, pendingPresetHasPose_,
                         pendingPresetPose_);
        pendingPresetShots_.clear();
        pendingPresetActiveShot_ = -1;
        pendingPresetHasShots_ = false;
        pendingPresetHasPose_ = false;
      }
      lastAutosave_ = glfwGetTime();  // el primer autoguardado, a los 5 minutos de cargar
      if (!pendingPngMeta_.empty()) {  // se abrió arrastrando un PNG de mcrt: su cámara y sus ajustes
        std::string m;
        applyPngMeta(pendingPngMeta_, m);
        stats_.message += " | " + m;
        pendingPngMeta_.clear();
      }
      needReset_ = true;
      ++convertSerial_;
      lastConvertOk_ = true;
      lastConvertMsg_ = msg;
    } else if (res == Converter::Result::Failed) {
      pendingPngMeta_.clear();
      stats_.message = "ERROR: " + msg;
      ++convertSerial_;
      lastConvertOk_ = false;
      lastConvertMsg_ = msg;
    }

    handleInput(dt);
    if (pendingMapRelease_) releaseMapTexture();
    updateZoneMap();

    ImGui_ImplVulkan_NewFrame();
    ImGui_ImplGlfw_NewFrame();
    ImGui::NewFrame();
    // Estadísticas para la UI
    const auto& si = tracer_.sceneInfo();
    stats_.gpu = ctx_.deviceName;
    stats_.hasScene = tracer_.hasScene();
    stats_.scenePath = si.sourcePath;
    stats_.blocks = si.blockCount;
    stats_.triangles = si.indices.size() / 3;
    stats_.emissiveTris = si.lights.size();
    stats_.emissiveBlocks = si.emissiveBlockCount;
    stats_.sceneMinY = si.boundsMin.y;
    stats_.sceneMaxY = si.boundsMax.y;
    stats_.samples = view_.accumulated;
    // Fuente real de la ultima preview presentada + swapchain: para verificar de un
    // vistazo que convergida manda OptiX/acumulado (como el PNG) y que es SDR sRGB.
    stats_.previewSource = lastSrc_ == PostSource::Dlss    ? "DLSS-RR"
                           : lastSrc_ == PostSource::Optix ? "OptiX"
                                                           : "Acumulado";
    stats_.swapchainInfo = swap_.info;
    stats_.maxSamples = uint32_t(std::max(0, settings_.maxSamples));
    stats_.frameMs = renderMs_ > 0.0f ? renderMs_ : frameMs_;  // frame de render completo
    stats_.uiMs = frameMs_;                                     // vuelta del bucle (la UI)
    stats_.renderW = view_.renderSize.width;
    stats_.renderH = view_.renderSize.height;
    stats_.outputW = view_.outputSize.width;
    stats_.outputH = view_.outputSize.height;
    stats_.dlssCompiled = DlssRR::compiledIn();
    stats_.dlssAvailable = dlss_.available();
    stats_.dlssStatus = dlss_.status();
    stats_.optixCompiled = OptixDenoiser::compiledIn();
    stats_.optixAvailable = optix_.available();
    stats_.optixStatus = optix_.status();
    stats_.optixMs = optix_.lastMs();
    stats_.converting = converter_.busy();
    stats_.convertStage = converter_.stage();
    stats_.convertLog = converter_.log();
    stats_.exporting = export_.active;
    stats_.exportProgress = export_.total ? float(export_.samplesDone) / float(export_.total) : 0.0f;
    stats_.shotCount = int(shots_.size());
    stats_.exportLabel = shotBatch_.active ? "Exportando toma " + std::to_string(shotBatch_.done + 1) + "/" +
                                                 std::to_string(shotBatch_.queue.size()) + "..."
                                           : std::string();
    // Barra de estado: qué se está renderizando (toma y posición en la cola) o reposo
    if (export_.cancelled) {
      stats_.renderStatus = "Cancelando el render...";
    } else if (shotBatch_.active && shotBatch_.current >= 0 &&
               shotBatch_.current < int(shots_.size())) {
      stats_.renderStatus = "Renderizando toma \"" + shots_[size_t(shotBatch_.current)].name + "\" (" +
                            std::to_string(shotBatch_.done + 1) + "/" +
                            std::to_string(shotBatch_.queue.size()) + ")";
    } else if (export_.active) {
      stats_.renderStatus = "Renderizando exportación (" + std::to_string(export_.samplesDone) + "/" +
                            std::to_string(export_.total) + " spp)";
    } else {
      stats_.renderStatus = "Sin render en curso";
    }
    stats_.hdriNames = hdriNames_;
    stats_.hdriLoaded = loadedHdri_;
    stats_.packs.clear();
    for (const auto& p : packs_) stats_.packs.push_back({p.name, p.path});
    stats_.packStatus = packStatus_;
    stats_.packPending = tracer_.hasScene() && (settings_.texturePack != scenePack_ ||
                                                (!settings_.texturePack.empty() && settings_.packMaxRes != scenePackRes_));
    stats_.sharcAvailable = tracer_.sharcAvailable();
    stats_.sharcStatus = tracer_.sharcStatus();
    stats_.curveStatus = tracer_.curveStatus();
    stats_.vramNote = viewBudget_.note;
    {  // Nerd statistics en vivo + último export
      stats_.nerd = lastExportNerd_;
      const VramBreakdown vb = vramBreakdown();
      for (int i = 0; i < 8; ++i) stats_.nerd.vramBytes[i] = vb.bytes[i];
      stats_.nerd.vramTotal = vb.total;
      stats_.nerd.processVram = ctx_.deviceMemoryUsage();
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Tab, false) && !ImGui::GetIO().WantTextInput) showUi_ = !showUi_;
    if (showUi_) drawSettingsPanel(settings_, camera_, stats_, requests_);
    drawAiButtonAndPanel();
    drawShotsPanel();
    drawShotPickerPopup();
    drawZoneSelector(zone_);  // también con la UI oculta (Tab)
    ImGui::Render();
    updateShots();
    updateAutosave();

    handleZoneResult();
    processUiRequests();
    updateTexturePack();
    updateEnvironment();
    renderFrame();

    char title[320];
    std::snprintf(title, sizeof(title), "mcrt - %s - %u muestras - %.1f ms - %s",
                  stats_.hasScene ? pathToUtf8(u8path(stats_.scenePath).filename()).c_str() : "sin escena",
                  view_.accumulated, renderMs_ > 0.0f ? renderMs_ : frameMs_, savedAgoText().c_str());
    glfwSetWindowTitle(window_, title);
    if (!opts_.autoExport.empty() && !autoExportStarted_ && tracer_.hasScene()) {
      startExport(opts_.autoExport, uint32_t(std::max(16, settings_.exportWidth)),
                  uint32_t(std::max(16, settings_.exportHeight)), uint32_t(settings_.exportSamples));
      autoExportStarted_ = true;
    }
    bool autoDone = (opts_.autoExport.empty() || autoExportStarted_) && !export_.active && !shotBatch_.active;
    if (opts_.autoFrames > 0 && frameCounter_ > opts_.autoFrames + 2 && !converter_.busy() && autoDone) break;
  }
  if (!opts_.autoSavePreset.empty()) {
    std::string err;
    std::printf("[auto] preset %s: %s\n", opts_.autoSavePreset.c_str(),
                savePresetTo(opts_.autoSavePreset, err) ? "guardado" : err.c_str());
  }
  shutdown();
  return 0;
}

// ---------------------------------------------------------------------------------------------
bool App::initWindowAndVulkan(std::string& error) {
  if (!glfwInit()) {
    error = "glfwInit falló";
    return false;
  }
  if (!glfwVulkanSupported()) {
    error = "GLFW no encuentra un loader Vulkan";
    return false;
  }
  glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
  window_ = glfwCreateWindow(opts_.width, opts_.height, "mcrt", nullptr, nullptr);
  if (!window_) {
    error = "No se pudo crear la ventana";
    return false;
  }
  glfwSetWindowUserPointer(window_, this);
  glfwSetDropCallback(window_, [](GLFWwindow* w, int count, const char** paths) {
    auto* app = static_cast<App*>(glfwGetWindowUserPointer(w));
    if (count > 0) app->onDrop(paths[0]);
  });
  glfwSetScrollCallback(window_, [](GLFWwindow* w, double, double dy) {
    static_cast<App*>(glfwGetWindowUserPointer(w))->onScroll(dy);
  });

  uint32_t n = 0;
  const char** exts = glfwGetRequiredInstanceExtensions(&n);
  ContextCreateInfo ci;
  ci.instanceExtensions.assign(exts, exts + n);
  ci.swapchain = true;
  ci.validation = opts_.validation;
  ci.requestDlssExtensions = DlssRR::compiledIn();
  ci.requestExternalMemory = OptixDenoiser::compiledIn();
  if (const char* dev = std::getenv("MCRT_DEVICE")) ci.preferredDevice = dev;
  if (!ctx_.init(ci, error)) return false;
  if (glfwCreateWindowSurface(ctx_.instance, window_, nullptr, &surface_) != VK_SUCCESS) {
    error = "glfwCreateWindowSurface falló";
    return false;
  }
  int w, h;
  glfwGetFramebufferSize(window_, &w, &h);
  if (!swap_.create(ctx_, surface_, uint32_t(w), uint32_t(h), opts_.vsync)) {
    error = "No se pudo crear el swapchain";
    return false;
  }

  VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  ai.commandPool = ctx_.commandPool;
  ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  ai.commandBufferCount = 1;
  ai.commandBufferCount = 2;  // franjas de trazado: una encolada mientras se graba la siguiente
  VK_CHECK(vkAllocateCommandBuffers(ctx_.device, &ai, cmdTraceSlot_));
  ai.commandBufferCount = 1;
  VK_CHECK(vkAllocateCommandBuffers(ctx_.device, &ai, &cmdPresent_));
  VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
  fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
  VK_CHECK(vkCreateFence(ctx_.device, &fci, nullptr, &frameFence_));
  VkSemaphoreCreateInfo sci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
  VK_CHECK(vkCreateSemaphore(ctx_.device, &sci, nullptr, &acquireSem_));

  if (!tracer_.init(ctx_, pathToUtf8(u8path(executableDir()) / "shaders"), error)) return false;
  tracer_.preparePassPipelines();
  dlss_.init(ctx_);
  optix_.init(ctx_);
  std::printf("[dlss] %s\n[optix] %s\n", dlss_.status().c_str(), optix_.status().c_str());
  if (const char* e = std::getenv("MCRT_VRAM_BALLAST_MB"); e && *e) {
    // Pruebas: ocupa VRAM de verdad (como un mundo enorme) para provocar la falta de memoria
    uint64_t want = uint64_t(std::atoll(e)) << 20, got = 0;
    try {
      VkThrowScope throwOnFailure;
      while (got < want) {
        const uint64_t chunk = std::min<uint64_t>(want - got, 256ull << 20);
        vramBallast_.push_back(createBuffer(ctx_, chunk, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, MemoryUsage::GpuOnly));
        got += chunk;
      }
    } catch (const VkError&) {
    }
    std::printf("[pruebas] lastre de VRAM: %llu de %llu MiB reservados\n", (unsigned long long)(got >> 20),
                (unsigned long long)(want >> 20));
  }
  return true;
}

void App::initImGui() {
  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  ImGui::StyleColorsDark();
  ImGui::GetStyle().WindowRounding = 0.0f;
  ImGui::GetStyle().Colors[ImGuiCol_WindowBg].w = 0.92f;
  ImGui_ImplGlfw_InitForVulkan(window_, true);
  ImGui_ImplVulkan_InitInfo ii{};
  ii.ApiVersion = VK_API_VERSION_1_3;
  ii.Instance = ctx_.instance;
  ii.PhysicalDevice = ctx_.physical;
  ii.Device = ctx_.device;
  ii.QueueFamily = ctx_.queueFamily;
  ii.Queue = ctx_.queue;
  ii.DescriptorPoolSize = 64;
  ii.MinImageCount = 2;
  ii.ImageCount = uint32_t(swap_.images.size());
  ii.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
  ii.UseDynamicRendering = true;
  ii.PipelineRenderingCreateInfo = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR};
  ii.PipelineRenderingCreateInfo.colorAttachmentCount = 1;
  ii.PipelineRenderingCreateInfo.pColorAttachmentFormats = &swap_.format;
  ii.CheckVkResultFn = checkVk;
  ImGui_ImplVulkan_Init(&ii);

  // Mapa del selector de zona: píxeles nítidos al acercar, filtrado al alejar
  VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
  sci.magFilter = VK_FILTER_NEAREST;
  sci.minFilter = VK_FILTER_LINEAR;
  sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
  sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  sci.maxLod = 0.0f;
  VK_CHECK(vkCreateSampler(ctx_.device, &sci, nullptr, &mapSampler_));
}

void App::shutdown() {
  saveShotsNow();
  if (mcp_) mcp_->stop();  // antes de destruir nada que usen sus tareas
  mapBuilder_.cancel();
  if (ctx_.device) vkDeviceWaitIdle(ctx_.device);
  if (ImGui::GetCurrentContext()) {
    releaseMapTexture();
    ImGui_ImplVulkan_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
  }
  if (mapSampler_) vkDestroySampler(ctx_.device, mapSampler_, nullptr);
  if (export_.target.valid()) tracer_.destroyTarget(export_.target);
  tracer_.destroyTarget(view_);
  for (Buffer& b : vramBallast_) destroyBuffer(ctx_, b);
  vramBallast_.clear();
  optix_.destroy();
  dlss_.destroy();
  tracer_.destroy();
  if (ctx_.device) {
    if (frameFence_) vkDestroyFence(ctx_.device, frameFence_, nullptr);
    if (acquireSem_) vkDestroySemaphore(ctx_.device, acquireSem_, nullptr);
    swap_.destroy(ctx_);
  }
  if (surface_) vkDestroySurfaceKHR(ctx_.instance, surface_, nullptr);
  ctx_.destroy();
  if (window_) glfwDestroyWindow(window_);
  glfwTerminate();
}

bool App::recreateSwapchain() {
  vkDeviceWaitIdle(ctx_.device);
  int w, h;
  glfwGetFramebufferSize(window_, &w, &h);
  if (!swap_.create(ctx_, surface_, uint32_t(w), uint32_t(h), opts_.vsync)) return false;
  // El semáforo de adquisición pudo quedar señalado si el acquire falló: recrearlo.
  vkDestroySemaphore(ctx_.device, acquireSem_, nullptr);
  VkSemaphoreCreateInfo sci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
  VK_CHECK(vkCreateSemaphore(ctx_.device, &sci, nullptr, &acquireSem_));
  ImGui_ImplVulkan_SetMinImageCount(2);
  swapDirty_ = false;
  needReset_ = true;
  return true;
}

// ---------------------------------------------------------------------------------------------
void App::onDrop(const std::string& path) { openFile(path); }

void App::onScroll(double dy) {
  if (ImGui::GetCurrentContext() && ImGui::GetIO().WantCaptureMouse) return;
  scrollAccum_ += float(dy);
}

void App::openFile(const std::string& path, bool pickZone) {
  std::string ext = lowerExt(path);
  converter_.configure(executableDir(), settings_.offlineConversion);
  if (ext == ".hdr") {
    settings_.hdri = path;
    settings_.useHdri = true;
    stats_.message = "HDRI: " + pathToUtf8(u8path(path).filename());
    return;
  }
  if (ext == ".png") {
    openPngSettings(path);
    return;
  }
  if (ext == ".exr") {  // EXR editado en Krita: se compone y se le aplica el look de su render
    std::string msg, err;
    stats_.message = bakeLookPng(path, "", bakedPngPath(path), msg, err) ? msg : "ERROR: EXR sin hornear: " + err;
    std::printf("%s\n", stats_.message.c_str());
    return;
  }
  if (ext == ".json") {  // preset completo (ajustes + tomas + cámara), igual que el diálogo de cargar
    std::string err;
    const bool ok = loadPresetFrom(path, err);
    stats_.message = ok ? "Preset cargado (con " + std::to_string(shots_.size()) + " tomas): " + path
                        : "ERROR: " + err;
    if (ok) presetPath_ = path;
    return;
  }
  if (converter_.busy()) {
    stats_.message = "Ya hay una conversión en curso";
    return;
  }
  const bool schematic =
      ext == ".schem" || ext == ".schematic" || ext == ".litematic" || ext == ".nbt" || ext == ".mcstructure";
  if (ext == ".glb" || ext == ".gltf") {
    setShotsSource(path, "");
    converter_.startGlb(path);
  } else if (ext == ".zip") {
    openZoneSelector(ZoneSelector::Kind::World, path);
    stats_.message = "Elige la zona de " + pathToUtf8(u8path(path).filename());
    return;
  } else if (schematic && pickZone) {
    openZoneSelector(ZoneSelector::Kind::Schematic, path);
    stats_.message = "Elige la zona de " + pathToUtf8(u8path(path).filename());
    return;
  } else if (schematic) {
    setShotsSource(path, "");
    converter_.startSchematic(path);
  } else {
    stats_.message = "Formato no soportado: " + ext;
    return;
  }
  stats_.message = "Abriendo " + pathToUtf8(u8path(path).filename()) + "...";
}

// ---------------------------------------------------------------------------------------------
// VRAM de la imagen de render (~264 B por píxel de render con ReSTIR completo): con escenas enormes
// se libera antes de subir la escena y se recrea al mayor tamaño que quepa, avisando en la UI.
namespace {
// Lo que la imagen no cuenta: DLSS-RR u OptiX al activarse. Medido en la RTX 3060 (driver 621) a 1600x900
// y 2560x1400: DLSS-RR 245/571 MB (~26 MB + 152 B/px), OptiX 436/1052 MB (~22 MB + 287 B/px). Con margen.
uint64_t denoiserBytes(bool dlss, bool optix, VkExtent2D rs, VkExtent2D os) {
  const uint64_t base = 128ull << 20;  // swapchain, ImGui, imprecisión del presupuesto del driver
  if (dlss) return base + (32ull << 20) + uint64_t(os.width) * os.height * 160;
  if (optix) return base + (32ull << 20) + uint64_t(rs.width) * rs.height * 300;
  return base;
}
struct ViewOption {
  float        scale;
  RestirMemory restir;
};
std::vector<ViewOption> viewOptions(float user) {
  return {{user, RestirMemory::Full},
          {user, RestirMemory::Reduced},
          {user, RestirMemory::Off},
          {std::min(user, 0.75f), RestirMemory::Off},
          {std::min(user, 0.5f), RestirMemory::Off}};
}
VkExtent2D scaledExtent(VkExtent2D os, float s) {
  return {std::max(1u, uint32_t(os.width * s)), std::max(1u, uint32_t(os.height * s))};
}
}  // namespace

// Texture pack elegido la última vez (%APPDATA%/mcrt/texture_pack.txt, una línea con la ruta)
static std::string lastTexturePackFile() {
  const char* base = std::getenv("APPDATA");
  return base ? pathToUtf8(u8path(base) / "mcrt" / "texture_pack.txt") : std::string();
}

std::string App::loadLastTexturePack() {
  const std::string f = lastTexturePackFile();
  if (f.empty()) return {};
  std::ifstream in(u8path(f));
  std::string line;
  std::getline(in, line);
  while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
  std::error_code ec;
  return line.empty() || !std::filesystem::exists(u8path(line), ec) ? std::string() : line;
}

void App::updateTexturePack() {
  converter_.setTexturePack(settings_.texturePack, settings_.packMaxRes);
  if (settings_.texturePack != savedPack_) {
    savedPack_ = settings_.texturePack;
    const std::string f = lastTexturePackFile();
    std::error_code ec;
    if (!f.empty()) {
      std::filesystem::create_directories(u8path(f).parent_path(), ec);
      std::ofstream(u8path(f)) << savedPack_ << '\n';
    }
  }
  // Otro pack (o resolución) para la escena abierta: se recargan sus GLB, sin volver a convertir.
  // Una petición que ya se hizo no se repite aunque falle (se vería el error, no un bucle).
  const bool differs = settings_.texturePack != scenePack_ ||
                       (!settings_.texturePack.empty() && settings_.packMaxRes != scenePackRes_);
  const std::string request = settings_.texturePack + "|" + std::to_string(settings_.packMaxRes);
  if (differs && request != packReloadRequest_ && tracer_.hasScene() && converter_.canReload() &&
      !converter_.busy() && !export_.active && !shotBatch_.active) {
    packReloadRequest_ = request;
    converter_.startReload();
  }
  if (!differs) packReloadRequest_.clear();
}

bool App::uploadScene(const SceneData& scene, std::string& error) {
  vkDeviceWaitIdle(ctx_.device);
  tracer_.destroyTarget(view_);  // se recrea en el siguiente renderFrame
  const VkExtent2D os = swap_.extent;
  const ViewOption smallest = viewOptions(std::clamp(settings_.renderScale, 0.25f, 1.0f)).back();
  const VkExtent2D rsMin = scaledExtent(os, smallest.scale);
  const uint64_t reserve = PathTracer::estimateTargetBytes(rsMin, os, smallest.restir) +
                           denoiserBytes(settings_.dlssRR && dlss_.available(), settings_.optixDenoiser && optix_.available(), rsMin, os);
  const bool ok = tracer_.setScene(scene, error, reserve);
  if (ok) {
    const double t0 = glfwGetTime();
    collider_.build(scene);
    std::printf("[colisión] %zu celdas de medio bloque en %.0f ms\n", collider_.cellCount(), (glfwGetTime() - t0) * 1000.0);
  } else {
    collider_.clear();
  }
  planViewBudget();
  return ok;
}

void App::planViewBudget() {
  viewBudget_ = ViewBudget{};
  const uint64_t free = ctx_.freeDeviceMemory();  // con view_ sin crear
  if (!free || !tracer_.hasScene()) return;       // sin VK_EXT_memory_budget no se limita
  const VkExtent2D os = swap_.extent;
  const float user = std::clamp(settings_.renderScale, 0.25f, 1.0f);
  const auto opts = viewOptions(user);
  size_t pick = opts.size() - 1;  // la más pequeña ya se reservó en setScene
  const bool dlss = settings_.dlssRR && dlss_.available(), optix = settings_.optixDenoiser && optix_.available();
  for (size_t i = 0; i < opts.size(); ++i) {
    const VkExtent2D rs = scaledExtent(os, opts[i].scale);
    if (PathTracer::estimateTargetBytes(rs, os, opts[i].restir) + denoiserBytes(dlss, optix, rs, os) <= free) {
      pick = i;
      break;
    }
  }
  if (pick == 0) return;
  viewBudget_.maxScale = opts[pick].scale;
  viewBudget_.restir = opts[pick].restir;
  std::string what;
  if (opts[pick].scale < user) what = "render interno al " + std::to_string(int(opts[pick].scale * 100 + 0.5f)) + " % de la ventana";
  if (settings_.restir && opts[pick].restir != RestirMemory::Full)
    what += std::string(what.empty() ? "" : " y ") +
            (opts[pick].restir == RestirMemory::Off ? "ReSTIR apagado" : "ReSTIR sin reuso temporal");
  if (!what.empty())
    viewBudget_.note = "AVISO: la escena deja poca VRAM libre (" + std::to_string(free >> 20) + " MB): " + what +
                       ". Con menos zona o menos altura vuelve a la calidad normal.";
}

bool App::ensureViewTarget() {
  const VkExtent2D os = swap_.extent;
  const float user = std::clamp(settings_.renderScale, 0.25f, 1.0f);
  const VkExtent2D rs = scaledExtent(os, std::min(user, viewBudget_.maxScale));
  if (view_.valid() && view_.renderSize.width == rs.width && view_.renderSize.height == rs.height &&
      view_.outputSize.width == os.width && view_.outputSize.height == os.height &&
      view_.restirMemory == viewBudget_.restir)
    return true;
  const uint64_t before = ctx_.deviceMemoryUsage();
  try {
    VkThrowScope throwOnFailure;
    tracer_.createTarget(view_, rs, os, viewBudget_.restir);
  } catch (const VkError& e) {  // createTarget ya liberó lo que llegó a reservar
    // No cabe (ventana más grande, otra app ocupó VRAM...): el siguiente escalón, y si no hay, sin imagen
    const auto opts = viewOptions(user);
    size_t next = 0;
    while (next < opts.size() && !(opts[next].scale < std::min(user, viewBudget_.maxScale) ||
                                   (opts[next].scale == std::min(user, viewBudget_.maxScale) &&
                                    int(opts[next].restir) > int(viewBudget_.restir))))
      ++next;
    if (next >= opts.size()) {
      stats_.message = std::string("ERROR: no cabe la imagen de render en la VRAM (") + e.what() +
                       "). Reduce la zona o cierra otras aplicaciones que usen la GPU.";
      return false;
    }
    viewBudget_.maxScale = opts[next].scale;
    viewBudget_.restir = opts[next].restir;
    viewBudget_.note = "AVISO: no cabía la imagen de render en la VRAM: se crea al " +
                       std::to_string(int(opts[next].scale * 100 + 0.5f)) + " % de la ventana" +
                       (opts[next].restir == RestirMemory::Full ? "" : opts[next].restir == RestirMemory::Off ? ", sin ReSTIR" : ", ReSTIR sin reuso temporal") + ".";
    return false;
  }
  const uint64_t after = ctx_.deviceMemoryUsage();
  std::printf("[vram] imagen de render %ux%u -> %ux%u (ReSTIR %s): +%.0f MB (estimado %.0f)\n", rs.width, rs.height,
              os.width, os.height,
              view_.restirMemory == RestirMemory::Full ? "completo" : view_.restirMemory == RestirMemory::Off ? "apagado" : "reducido",
              after > before ? double(after - before) / double(1 << 20) : 0.0,
              double(PathTracer::estimateTargetBytes(rs, os, view_.restirMemory)) / double(1 << 20));
  needReset_ = true;
  ++viewGen_;  // un frame de la vista a medias ya no vale
  return true;
}

// ---------------------------------------------------------------------------------------------
// Selector de zona
void App::openZoneSelector(ZoneSelector::Kind kind, const std::string& path) {
  mapBuilder_.cancel();
  if (mapSet_) pendingMapRelease_ = true;  // la textura anterior puede estar en el frame en curso
  ZoneSelector z;
  z.open = true;
  z.kind = kind;
  z.path = path;
  const McschemoraTool tool{converter_.mcschemoraPath(), settings_.offlineConversion};
  if (kind == ZoneSelector::Kind::World) {
    z.info = converter_.queryWorld(path);
    z.world.dimension = "overworld";
    if (z.info.ok) {
      z.rect = BlockRect{z.info.spawnX - 48, z.info.spawnZ - 48, z.info.spawnX + 48, z.info.spawnZ + 48};
      // PARA CLAUDE: maxY por defecto = altura maxima (320), no spawn+60, para que
      // nada alto salga cortado al cargar un zip (Bryan, 2026-12-21).
      z.world.minY = std::max(-64, z.info.spawnY - 40);
      z.world.maxY = 320;
      z.fitSelection = true;  // empezar mirando el spawn, no el mundo entero
      mapBuilder_.startWorld(tool, path, z.world.dimension);
    }
  } else {
    mapBuilder_.startSchematic(tool, path);  // el rectángulo por defecto (todo) llega con el mapa
  }
  zone_ = std::move(z);
  zoneActive_ = true;
  mapUploadTime_ = 0.0;
}

void App::releaseMapTexture() {
  if (!mapSet_ && !mapTex_.image) {
    pendingMapRelease_ = false;
    return;
  }
  vkQueueWaitIdle(ctx_.queue);  // el último frame que dibujó el mapa puede seguir en la GPU
  if (mapSet_) ImGui_ImplVulkan_RemoveTexture(mapSet_);
  mapSet_ = VK_NULL_HANDLE;
  destroyImage(ctx_, mapTex_);
  mapTex_ = Image{};
  zone_.texture = 0;
  zone_.mapW = zone_.mapH = 0;
  pendingMapRelease_ = false;
}

void App::updateZoneMap() {
  if (!zoneActive_) return;
  zone_.status = mapBuilder_.status();
  // Mientras carga, subir como mucho 4 veces por segundo (cada subida espera a la GPU)
  const double now = glfwGetTime();
  if (zone_.status.running && now - mapUploadTime_ < 0.25) return;
  if (!mapBuilder_.takeImage(mapCpu_) || mapCpu_.width <= 0 || mapCpu_.height <= 0) return;
  mapUploadTime_ = now;
  const uint32_t w = uint32_t(mapCpu_.width), h = uint32_t(mapCpu_.height);
  try {
    VkThrowScope throwScope;  // sin VRAM: error en el diálogo en vez de cerrar la app
    if (mapTex_.image && mapTex_.extent.width == w && mapTex_.extent.height == h) {
      vkQueueWaitIdle(ctx_.queue);
      updateTextureRGBA8(ctx_, mapTex_, mapCpu_.rgba.data());
    } else {
      releaseMapTexture();
      mapTex_ = createTextureRGBA8(ctx_, mapCpu_.rgba.data(), w, h, false);  // swapchain UNORM
      mapSet_ = ImGui_ImplVulkan_AddTexture(mapSampler_, mapTex_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }
  } catch (const VkError& e) {
    releaseMapTexture();
    zone_.status.error = std::string("No cabe el mapa en la VRAM: ") + e.what();
    return;
  }
  zone_.texture = ImTextureID(mapSet_);
  zone_.mapW = mapCpu_.width;
  zone_.mapH = mapCpu_.height;
  zone_.mapScale = mapCpu_.pxPerBlock;
  zone_.mapX = mapCpu_.originX;
  zone_.mapZ = mapCpu_.originZ;
}

void App::handleZoneResult() {
  ZoneSelector& z = zone_;
  if (z.dimensionChanged) {
    z.dimensionChanged = false;
    mapBuilder_.cancel();
    z.texture = 0;  // ya no se dibuja; se libera al empezar el siguiente frame
    pendingMapRelease_ = true;
    mapBuilder_.startWorld({converter_.mcschemoraPath(), settings_.offlineConversion}, z.path, z.world.dimension);
  }
  if (!z.closed) return;
  z.closed = false;
  zoneActive_ = false;
  mapBuilder_.requestStop();  // no esperar: puede estar a mitad de un render de mcschemora
  z.texture = 0;
  pendingMapRelease_ = true;
  const bool confirmed = z.confirmed, whole = z.wholeFile;
  z.confirmed = z.wholeFile = false;
  if (!confirmed && !whole) {
    stats_.message = "Zona cancelada";
    return;
  }
  if (converter_.busy()) {
    stats_.message = "Ya hay una conversión en curso";
    return;
  }
  converter_.configure(executableDir(), settings_.offlineConversion);
  const std::string name = pathToUtf8(u8path(z.path).filename());
  if (z.kind == ZoneSelector::Kind::World) {
    WorldSelection sel = z.world;
    sel.x0 = z.rect.x0;
    sel.z0 = z.rect.z0;
    sel.x1 = z.rect.x1;
    sel.z1 = z.rect.z1;
    setShotsSource(z.path, "world " + sel.dimension + " " + std::to_string(sel.x0) + " " + std::to_string(sel.z0) + " " +
                               std::to_string(sel.x1) + " " + std::to_string(sel.z1) + " " + std::to_string(sel.minY) + " " +
                               std::to_string(sel.maxY));
    converter_.startWorld(z.path, sel);
    stats_.message = "Convirtiendo zona del mundo...";
  } else if (whole) {
    setShotsSource(z.path, "");
    converter_.startSchematic(z.path);
    stats_.message = "Abriendo " + name + "...";
  } else {
    setShotsSource(z.path, "zone " + std::to_string(z.rect.x0) + " " + std::to_string(z.rect.z0) + " " +
                               std::to_string(z.rect.x1) + " " + std::to_string(z.rect.z1));
    converter_.startSchematicZone(z.path, z.rect);
    stats_.message = "Abriendo zona de " + name + "...";
  }
}

namespace {
// Valores de la navegación de Blender (Preferencias > Navegación)
constexpr float  kOrbitDegPerPx = 0.4f;   // Orbit Sensitivity
constexpr float  kRotateStepDeg = 15.0f;  // Rotation Angle (teclado numérico 4/6/8/2)
constexpr double kSmoothViewS = 0.2;      // Smooth View (200 ms)
constexpr float  kWalkDegPerPx = 0.15f;   // mirar en Walk
constexpr float  kDollyPxPerStep = 25.0f; // Ctrl+central: píxeles de arrastre por paso de zoom
constexpr double kDoubleTapS = 0.3;       // modo Minecraft: doble Espacio
float lerpAngle(float a, float b, float t) {
  const float d = std::fmod(b - a + 540.0f, 360.0f) - 180.0f;  // por el camino corto
  return std::fmod(a + d * t + 360.0f, 360.0f);
}
}  // namespace

float App::curveDropAt(const glm::vec3& p, const glm::vec3& center) const {
  if (!settings_.curvedWorld || !tracer_.curvePipelinesReady() || !tracer_.hasScene()) return 0.0f;
  const glm::vec2 q = glm::vec2(p.x, p.z) - glm::vec2(center.x, center.z);
  return glm::dot(q, q) * 0.5f / std::max(settings_.planetRadius, 1.0f);  // como curveDrop (pathtrace.glsl)
}

void App::startCameraAnim(const Camera& to) {
  camAnim_.from = camera_;
  camAnim_.to = to;
  camAnim_.t0 = glfwGetTime();
  camAnim_.active = true;
}

void App::updateCameraAnim() {
  if (!camAnim_.active) return;
  const float t = float((glfwGetTime() - camAnim_.t0) / kSmoothViewS);
  const Camera& a = camAnim_.from;
  const Camera& b = camAnim_.to;
  if (t >= 1.0f) {
    camera_ = b;
    camAnim_.active = false;
    return;
  }
  const float s = t * t * (3.0f - 2.0f * t);
  camera_ = b;
  camera_.target = glm::mix(a.target, b.target, s);
  camera_.distance = a.distance * std::pow(b.distance / a.distance, s);
  camera_.yaw = lerpAngle(a.yaw, b.yaw, s);
  camera_.pitch = glm::mix(a.pitch, b.pitch, s);
}

// Punto bajo el cursor en el plano del pivote (perpendicular a la vista)
glm::vec3 App::cursorOnPivotPlane(double x, double y, int ww, int wh) const {
  const float nx = float(2.0 * x / std::max(1, ww) - 1.0), ny = float(1.0 - 2.0 * y / std::max(1, wh));
  const float th = std::tan(glm::radians(settings_.fov) * 0.5f), aspect = float(ww) / float(std::max(1, wh));
  const glm::vec3 f = camera_.forward(), r = camera_.right(), u = glm::normalize(glm::cross(r, f));
  return camera_.target + (r * nx * th * aspect + u * ny * th) * camera_.distance;
}

// Zoom manteniendo p bajo el cursor (Zoom to Mouse Position): el pivote se acerca a p en la misma
// proporción que la distancia
void App::zoomAt(float steps, const glm::vec3& p) {
  const float d0 = camera_.distance;
  camera_.zoom(steps);
  camera_.target += (p - camera_.target) * (1.0f - camera_.distance / d0);
}

void App::setWalk(bool on, bool cancel, bool minecraft) {
  if (on == walk_.active) return;
  walk_.active = on;
  if (on) walk_.minecraft = minecraft;
  if (on && minecraft) {  // el jugador empieza volando (sin colisiones) donde está la cámara
    player_ = PlayerState{};
    // Lo que se veía bajo la cámara con el mundo curvado alrededor del pivote, en coordenadas planas
    player_.feet = camera_.position() + glm::vec3(0.0f, curveDropAt(camera_.position(), camera_.target) - kPlayerEye, 0.0f);
    lastSpacePress_ = -1.0;
    spaceDown_ = glfwGetKey(window_, GLFW_KEY_SPACE) == GLFW_PRESS;
  }
  ImGuiIO& io = ImGui::GetIO();
  if (on) {
    camAnim_.active = false;
    walk_.saved = camera_;
    glfwSetInputMode(window_, GLFW_CURSOR, GLFW_CURSOR_DISABLED);
    if (glfwRawMouseMotionSupported()) glfwSetInputMode(window_, GLFW_RAW_MOUSE_MOTION, GLFW_TRUE);
    io.ConfigFlags |= ImGuiConfigFlags_NoMouse;  // el panel no reacciona mientras se mira con el ratón
    stats_.message = minecraft ? "Modo Minecraft (volando, sin colisiones): ratón para mirar, WASD para moverse, Espacio "
                                 "sube, Shift baja, Ctrl esprinta, rueda = velocidad. Doble Espacio: caminar con gravedad. "
                                 "Esc o Win para salir."
                               : "Walk: ratón para mirar, WASD/QE para moverse (Shift rápido, Alt lento), rueda = velocidad. "
                                 "Clic izquierdo/Enter confirma, clic derecho/Esc cancela.";
  } else {
    if (cancel) camera_ = walk_.saved;
    glfwSetInputMode(window_, GLFW_CURSOR, GLFW_CURSOR_NORMAL);
    io.ConfigFlags &= ~ImGuiConfigFlags_NoMouse;
    stats_.message = walk_.minecraft ? "Modo Minecraft: fuera" : cancel ? "Walk cancelado" : "Walk: vista confirmada";
  }
  glfwGetCursorPos(window_, &lastX_, &lastY_);  // sin salto del cursor al cambiar de modo
}

void App::handleInput(float dt) {
  ImGuiIO& io = ImGui::GetIO();
  double x, y;
  glfwGetCursorPos(window_, &x, &y);
  int ww, wh, fw, fh;
  glfwGetWindowSize(window_, &ww, &wh);
  glfwGetFramebufferSize(window_, &fw, &fh);
  double dx = x - lastX_, dy = y - lastY_;
  lastX_ = x;
  lastY_ = y;
  float radius = tracer_.hasScene()
                     ? glm::length(tracer_.sceneInfo().boundsMax - tracer_.sceneInfo().boundsMin) * 0.5f
                     : 10.0f;
  const float th = std::tan(glm::radians(settings_.fov) * 0.5f);
  const float panPerPx = 2.0f * th / float(std::max(1, wh));  // en fracciones de la distancia: sigue al cursor
  updateCameraAnim();

  const bool left = glfwGetMouseButton(window_, GLFW_MOUSE_BUTTON_LEFT) == GLFW_PRESS;
  const bool rightBtn = glfwGetMouseButton(window_, GLFW_MOUSE_BUTTON_RIGHT) == GLFW_PRESS;
  const bool middle = glfwGetMouseButton(window_, GLFW_MOUSE_BUTTON_MIDDLE) == GLFW_PRESS;
  const bool shift = glfwGetKey(window_, GLFW_KEY_LEFT_SHIFT) == GLFW_PRESS || glfwGetKey(window_, GLFW_KEY_RIGHT_SHIFT) == GLFW_PRESS;
  const bool ctrl = glfwGetKey(window_, GLFW_KEY_LEFT_CONTROL) == GLFW_PRESS || glfwGetKey(window_, GLFW_KEY_RIGHT_CONTROL) == GLFW_PRESS;
  const bool alt = glfwGetKey(window_, GLFW_KEY_LEFT_ALT) == GLFW_PRESS || glfwGetKey(window_, GLFW_KEY_RIGHT_ALT) == GLFW_PRESS;

  // Ctrl+S (guardar) no debe mover al personaje con la S: al pulsar Ctrl, WASD queda
  // bloqueado 2 s, y una tecla WASD pulsada con Ctrl ya apretado no mueve hasta soltarla
  // (aunque Ctrl+S se mantenga más de 2 s). wasd[] = W, A, S, D ya filtradas.
  const double nowInput = glfwGetTime();
  if (ctrl && !ctrlDown_) wasdBlockUntil_ = nowInput + 2.0;
  ctrlDown_ = ctrl;
  const int wasdKeys[4] = {GLFW_KEY_W, GLFW_KEY_A, GLFW_KEY_S, GLFW_KEY_D};
  bool wasd[4];
  for (int i = 0; i < 4; ++i) {
    const bool down = glfwGetKey(window_, wasdKeys[i]) == GLFW_PRESS;
    if (down && !wasdDown_[i] && ctrl) wasdSuppressed_[i] = true;
    if (!down) wasdSuppressed_[i] = false;
    wasdDown_[i] = down;
    wasd[i] = down && !wasdSuppressed_[i] && nowInput >= wasdBlockUntil_;
  }

  // ---- Walk (Shift+`, como Blender) ----
  // La tecla física a la izquierda del 1 (` en inglés, º en español)
  const bool grave = glfwGetKey(window_, GLFW_KEY_GRAVE_ACCENT) == GLFW_PRESS;
  if (grave && !graveDown_ && shift && !io.WantCaptureKeyboard && tracer_.hasScene()) setWalk(!walk_.active, false);
  graveDown_ = grave;
  // Atajos configurables: también dentro del modo inmersivo (Walk/Minecraft), antes de que
  // esos modos se queden el teclado y devuelvan el control
  if (processHotkeys()) { leftDown_ = left; dragging_ = true; return; }
  if (walk_.active && walk_.minecraft) {
    // Como el vuelo del modo creativo: sin colisiones; sale con Esc, Win o al perder el foco
    const bool unfocused = glfwGetWindowAttrib(window_, GLFW_FOCUSED) == 0;
    if (glfwGetKey(window_, GLFW_KEY_ESCAPE) == GLFW_PRESS || glfwGetKey(window_, GLFW_KEY_LEFT_SUPER) == GLFW_PRESS ||
        glfwGetKey(window_, GLFW_KEY_RIGHT_SUPER) == GLFW_PRESS || unfocused) {
      setWalk(false, false);
      leftDown_ = left;
      dragging_ = true;
      return;
    }
    camera_.yaw = std::fmod(camera_.yaw - float(dx) * kWalkDegPerPx + 360.0f, 360.0f);
    camera_.pitch = std::clamp(camera_.pitch + float(dy) * kWalkDegPerPx, -89.0f, 89.0f);
    if (scrollAccum_ != 0.0f) walk_.speed = std::clamp(walk_.speed * std::pow(1.2f, scrollAccum_), 0.05f, 20.0f);
    scrollAccum_ = 0.0f;
    // Doble Espacio (como en creativo): volar sin colisiones <-> caminar con gravedad
    const bool space = glfwGetKey(window_, GLFW_KEY_SPACE) == GLFW_PRESS;
    if (space && !spaceDown_) {
      const double now = glfwGetTime();
      if (lastSpacePress_ > 0.0 && now - lastSpacePress_ < kDoubleTapS) {
        player_.flying = !player_.flying;
        player_.vel = glm::vec3(0.0f);
        if (!player_.flying) unstuckPlayer(player_, collider_);
        stats_.message = player_.flying ? "Modo Minecraft: volando (sin colisiones)" : "Modo Minecraft: caminando (gravedad y colisiones)";
        lastSpacePress_ = -1.0;
      } else {
        lastSpacePress_ = now;
      }
    }
    spaceDown_ = space;
    PlayerInput in;
    if (wasd[0]) in.move.y += 1;
    if (wasd[2]) in.move.y -= 1;
    if (wasd[3]) in.move.x += 1;
    if (wasd[1]) in.move.x -= 1;
    if (glm::length(in.move) > 0.0f) in.move = glm::normalize(in.move);  // en diagonal no va más rápido
    in.jump = space;
    in.sneak = shift;
    in.sprint = ctrl;
    in.speedScale = settings_.moveSpeed * walk_.speed;
    PlayerEnv env;
    if (settings_.ocean) env.oceanY = settings_.oceanY;
    const SceneData& si = tracer_.sceneInfo();
    env.voidY = std::min(si.boundsMin.y, settings_.ocean ? settings_.oceanY : si.boundsMin.y) - 64.0f;
    stepPlayer(player_, in, glm::radians(camera_.yaw), collider_, env, dt);
    // La cámara en los ojos (el mundo esférico se centra bajo ellos: ahí no baja nada)
    const glm::vec3 eye = player_.feet + glm::vec3(0.0f, !player_.flying && shift ? kPlayerEyeSneak : kPlayerEye, 0.0f);
    camera_.target = eye + camera_.forward() * camera_.distance;
    return;
  }
  if (walk_.active) {
    if (left || glfwGetKey(window_, GLFW_KEY_ENTER) == GLFW_PRESS || glfwGetKey(window_, GLFW_KEY_SPACE) == GLFW_PRESS) {
      setWalk(false, false);
      leftDown_ = left;
      dragging_ = true;  // soltar el clic de confirmar no enfoca
    } else if (rightBtn || glfwGetKey(window_, GLFW_KEY_ESCAPE) == GLFW_PRESS) {
      setWalk(false, true);
    } else {
      // Mirar: la cámara se queda donde está y gira la dirección de la vista
      const glm::vec3 pos = camera_.position();
      camera_.yaw = std::fmod(camera_.yaw - float(dx) * kWalkDegPerPx + 360.0f, 360.0f);
      camera_.pitch = std::clamp(camera_.pitch + float(dy) * kWalkDegPerPx, -89.0f, 89.0f);
      camera_.target = pos + camera_.forward() * camera_.distance;
      if (scrollAccum_ != 0.0f) walk_.speed = std::clamp(walk_.speed * std::pow(1.2f, scrollAccum_), 0.05f, 20.0f);
      scrollAccum_ = 0.0f;
      float speed = settings_.moveSpeed * walk_.speed * std::max(2.0f, radius * 0.6f) * dt;
      if (shift) speed *= 4.0f;
      if (alt) speed *= 0.25f;
      glm::vec3 m(0.0f);
      if (wasd[0]) m.z += 1;
      if (wasd[2]) m.z -= 1;
      if (wasd[3]) m.x += 1;
      if (wasd[1]) m.x -= 1;
      if (glfwGetKey(window_, GLFW_KEY_E) == GLFW_PRESS) m.y += 1;
      if (glfwGetKey(window_, GLFW_KEY_Q) == GLFW_PRESS) m.y -= 1;
      if (m != glm::vec3(0.0f)) camera_.move(m * speed);
      return;
    }
  }

  if (!io.WantCaptureMouse) {
    if (left && !leftDown_) {
      pressX_ = x;
      pressY_ = y;
      dragging_ = false;
    }
    if (left && (std::abs(x - pressX_) + std::abs(y - pressY_) > 4.0)) dragging_ = true;
    if (left && dragging_) {
      camAnim_.active = false;
      camera_.orbit(float(dx) * kOrbitDegPerPx, float(dy) * kOrbitDegPerPx);
    }
    if (!left && leftDown_ && !dragging_ && view_.valid()) {
      // Click sin arrastrar: fijar el enfoque en ese punto del mundo (sonda al empezar el frame)
      double sx = x * fw / std::max(1, ww), sy = y * fh / std::max(1, wh);
      pickU_ = float(sx / std::max(1u, view_.outputSize.width));
      pickV_ = float(sy / std::max(1u, view_.outputSize.height));
      pickRequested_ = true;
    }
    leftDown_ = left;
    // Botón central como Blender: orbitar; Shift = desplazar; Ctrl = dolly (arrastre vertical)
    if (middle && !mmbDown_) {
      mmbMode_ = shift ? 1 : ctrl ? 2 : 0;
      dollyPoint_ = cursorOnPivotPlane(x, y, ww, wh);
    }
    if (middle && (dx != 0.0 || dy != 0.0)) {
      camAnim_.active = false;
      if (mmbMode_ == 1) camera_.pan(float(dx) * panPerPx, float(dy) * panPerPx);
      else if (mmbMode_ == 2) zoomAt(-float(dy) / kDollyPxPerStep, dollyPoint_);
      else camera_.orbit(float(dx) * kOrbitDegPerPx, float(dy) * kOrbitDegPerPx);
    }
    mmbDown_ = middle;
    if (rightBtn && (dx != 0.0 || dy != 0.0)) {
      camAnim_.active = false;
      camera_.pan(float(dx) * panPerPx, float(dy) * panPerPx);
    }
    if (scrollAccum_ != 0.0f) {  // Zoom to Mouse Position
      camAnim_.active = false;
      zoomAt(scrollAccum_, cursorOnPivotPlane(x, y, ww, wh));
    }
  } else {
    leftDown_ = false;
    mmbDown_ = false;
  }
  scrollAccum_ = 0.0f;

  if (!io.WantCaptureKeyboard) {
    float speed = settings_.moveSpeed * std::max(2.0f, radius * 0.6f) * dt;
    if (shift) speed *= 4.0f;
    glm::vec3 m(0.0f);
    if (wasd[0]) m.z += 1;
    if (wasd[2]) m.z -= 1;
    if (wasd[3]) m.x += 1;
    if (wasd[1]) m.x -= 1;
    if (glfwGetKey(window_, GLFW_KEY_E) == GLFW_PRESS) m.y += 1;
    if (glfwGetKey(window_, GLFW_KEY_Q) == GLFW_PRESS) m.y -= 1;
    if (m != glm::vec3(0.0f)) {
      camAnim_.active = false;
      camera_.move(m * speed);
    }
    // Teclado numérico como Blender: 1/3/7 frente/derecha/arriba (Ctrl: la opuesta), 4/6/8/2 giran
    // kRotateStepDeg, +/- zoom; Inicio y . del teclado numérico encuadran. Todo con Smooth View.
    Camera to = camAnim_.active ? camAnim_.to : camera_;
    bool view = false;
    if (ImGui::IsKeyPressed(ImGuiKey_Keypad1, false)) { to.yaw = ctrl ? 180.0f : 0.0f; to.pitch = 0.0f; view = true; }
    if (ImGui::IsKeyPressed(ImGuiKey_Keypad3, false)) { to.yaw = ctrl ? 270.0f : 90.0f; to.pitch = 0.0f; view = true; }
    if (ImGui::IsKeyPressed(ImGuiKey_Keypad7, false)) { to.pitch = ctrl ? -89.0f : 89.0f; view = true; }
    if (ImGui::IsKeyPressed(ImGuiKey_Keypad4)) { to.orbit(-kRotateStepDeg, 0.0f); view = true; }
    if (ImGui::IsKeyPressed(ImGuiKey_Keypad6)) { to.orbit(kRotateStepDeg, 0.0f); view = true; }
    if (ImGui::IsKeyPressed(ImGuiKey_Keypad8)) { to.orbit(0.0f, kRotateStepDeg); view = true; }
    if (ImGui::IsKeyPressed(ImGuiKey_Keypad2)) { to.orbit(0.0f, -kRotateStepDeg); view = true; }
    if (ImGui::IsKeyPressed(ImGuiKey_KeypadAdd)) { to.zoom(1.0f); view = true; }
    if (ImGui::IsKeyPressed(ImGuiKey_KeypadSubtract)) { to.zoom(-1.0f); view = true; }
    if (view) startCameraAnim(to);
    if (ImGui::IsKeyPressed(ImGuiKey_Home, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadDecimal, false))
      requests_.frameScene = true;
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_O, false)) requests_.openFile = true;
  }
}

// Preset completo: la configuración global (sin el override de la toma activa) y todas las tomas
// con sus overrides, en el mismo JSON. Los presets viejos sin "shots" cargan igual que antes.
bool App::savePresetTo(const std::string& path, std::string& error, bool autosave) {
  const RenderSettings global = activeShot_ >= 0 ? globalSettings_ : userSettings();
  nlohmann::json j = nlohmann::json::parse(settingsToJsonText(global), nullptr, false);
  if (j.is_discarded()) { error = "No se pudo serializar el preset"; return false; }
  j["shots"] = nlohmann::json::parse(shotsToJsonText(shots_));
  j["activeShot"] = activeShot_;
  // Pose de la cámara libre/actual: sin esto al cargar el preset la cámara se quedaba donde estaba
  j["cameraPose"] = {{"target", {camera_.target.x, camera_.target.y, camera_.target.z}},
                     {"yaw", camera_.yaw},
                     {"pitch", camera_.pitch},
                     {"distance", camera_.distance}};
  std::ofstream f(u8path(path));
  if (!f) { error = "No se puede escribir " + path; return false; }
  f << j.dump(2);
  if (!f) return false;
  lastSaveAt_ = glfwGetTime();
  lastSaveAuto_ = autosave;
  return true;
}

// Para la barra de título: cuánto hace del último guardado, manual o autoguardado
std::string App::savedAgoText() const {
  if (lastSaveAt_ < 0.0) return "sin guardar";
  const long long mins = static_cast<long long>((glfwGetTime() - lastSaveAt_) / 60.0);
  const char* what = lastSaveAuto_ ? "autoguardado" : "guardado";
  if (mins < 1) return std::string(what) + " ahora mismo";
  if (mins < 60) return std::string(what) + " hace " + std::to_string(mins) + (mins == 1 ? " minuto" : " minutos");
  const long long hours = mins / 60, rest = mins % 60;
  return std::string(what) + " hace " + std::to_string(hours) + (hours == 1 ? " hora y " : " horas y ") +
         std::to_string(rest) + (rest == 1 ? " minuto" : " minutos");
}

bool App::loadPresetFrom(const std::string& path, std::string& error) {
  std::ifstream f(u8path(path));
  if (!f) { error = "No se puede abrir " + path; return false; }
  nlohmann::json j = nlohmann::json::parse(f, nullptr, false);
  if (j.is_discarded() || !j.is_object()) { error = "JSON inválido: " + path; return false; }
  RenderSettings s = settings_;
  if (!applySettingsJsonText(s, j.dump(), error)) { error = "Preset " + path + ": " + error; return false; }
  settings_ = s;
  globalSettings_ = s;
  activeShot_ = -1;
  // Tomas: si el preset trae "shots", reemplazan a las actuales (también si trae menos);
  // un preset viejo sin "shots" no toca las de la escena
  std::vector<Shot> loaded;
  const bool hasShots = j.contains("shots") && j["shots"].is_array();
  if (hasShots && !shotsFromJsonText(loaded, j["shots"].dump(), error)) return false;
  const int active = j.value("activeShot", -1);
  // Pose: cameraPose si viene; si no (presets de antes), la de la toma activa guardada
  Camera pose = camera_;
  bool hasPose = false;
  if (j.contains("cameraPose") && j["cameraPose"].is_object()) {
    const auto& cp = j["cameraPose"];
    if (cp.contains("target") && cp["target"].is_array() && cp["target"].size() == 3) {
      pose.target = {cp["target"][0].get<float>(), cp["target"][1].get<float>(), cp["target"][2].get<float>()};
      pose.yaw = cp.value("yaw", pose.yaw);
      pose.pitch = cp.value("pitch", pose.pitch);
      pose.distance = cp.value("distance", pose.distance);
      hasPose = true;
    }
  } else if (active >= 0 && active < int(loaded.size())) {
    const Shot& sh = loaded[size_t(active)];
    pose.target = sh.target;
    pose.yaw = sh.yaw;
    pose.pitch = sh.pitch;
    pose.distance = sh.distance;
    hasPose = true;
  }
  if (tracer_.hasScene()) {
    if (hasShots) applyPresetShots(std::move(loaded), active, hasPose, pose);
    else if (hasPose) { camAnim_.active = false; camera_ = pose; }
  } else if (hasShots || hasPose) {  // se aplican al cargar la escena
    pendingPresetShots_ = std::move(loaded);
    pendingPresetHasShots_ = hasShots;
    pendingPresetActiveShot_ = active;
    pendingPresetHasPose_ = hasPose;
    pendingPresetPose_ = pose;
  }
  needReset_ = true;
  return true;
}

void App::applyPresetShots(std::vector<Shot> loaded, int active, bool hasPose, const Camera& pose) {
  shots_ = std::move(loaded);  // reemplazo total: cargar 22 tras 33 deja 22, no 33
  shotsDirty_ = true;          // quedan también como tomas de esta escena
  activeShot_ = -1;
  if (active >= 0 && active < int(shots_.size())) {
    // Toma activa con su override sobre la global recién cargada, sin animar la cámara:
    // la pose guardada manda (puede diferir de la toma si se movió tras guardarla)
    RenderSettings eff = globalSettings_;
    std::string err;
    if (!applySettingsJsonText(eff, shots_[size_t(active)].overrideJson, err))
      stats_.message = "Toma \"" + shots_[size_t(active)].name + "\": " + err;
    applyUserSettings(eff);
    activeShot_ = active;
  }
  if (hasPose) {
    camAnim_.active = false;
    camera_.target = pose.target;
    camera_.yaw = pose.yaw;
    camera_.pitch = pose.pitch;
    camera_.distance = pose.distance;
  }
}

// Atajos: %APPDATA%/mcrt/hotkeys.json (como el último texture pack). Sin archivo, los de fábrica.
static std::string hotkeysFile() {
  const char* base = std::getenv("APPDATA");
  return base ? pathToUtf8(u8path(base) / "mcrt" / "hotkeys.json") : std::string();
}
bool App::processHotkeys() {
  if (rebinding_ >= 0) return false;
  if (!walk_.active && ImGui::GetIO().WantCaptureKeyboard) return false;  // escribiendo en un campo
  if (hotkeyPressed(0)) requests_.savePreset = true;
  if (hotkeyPressed(1) && tracer_.hasScene()) addShot();
  if (hotkeyPressed(2)) setFastMode(!fast_.on);
  if (hotkeyPressed(3) && tracer_.hasScene()) {  // Z: entrar/salir del modo Minecraft (el muñeco)
    if (walk_.active && walk_.minecraft) setWalk(false, false);
    else {
      if (walk_.active) setWalk(false, false);  // Walk de Blender -> Minecraft
      setWalk(true, false, true);
    }
    return true;  // el cursor cambió de modo: no procesar el ratón este frame
  }
  return false;
}
void App::loadHotkeys() {
  hotkeys_ = {Hotkey{ImGuiKey_S, true}, Hotkey{ImGuiKey_R}, Hotkey{ImGuiKey_F}, Hotkey{ImGuiKey_Z}};
  const std::string f = hotkeysFile();
  std::ifstream in(u8path(f));
  if (!in) return;
  nlohmann::json j = nlohmann::json::parse(in, nullptr, false);
  if (j.is_discarded()) return;
  const char* names[4] = {"save", "shot", "fast", "nav"};
  for (int i = 0; i < 4; ++i) {
    if (!j.contains(names[i])) continue;
    const auto& h = j[names[i]];
    const int key = h.value("key", 0);
    if (key < ImGuiKey_NamedKey_BEGIN || key >= ImGuiKey_NamedKey_END) continue;
    hotkeys_[size_t(i)] = {key, h.value("ctrl", false), h.value("shift", false), h.value("alt", false)};
  }
  // P era el default anterior de guardar toma; el nuevo es R
  if (hotkeys_[1].key == ImGuiKey_P && !hotkeys_[1].ctrl && !hotkeys_[1].shift && !hotkeys_[1].alt)
    hotkeys_[1] = Hotkey{ImGuiKey_R};
}
// Sonidos de UI: %APPDATA%/mcrt/ui_sounds.txt con "1" o "0" (como el último texture pack)
static std::string uiSoundsFile() {
  const char* base = std::getenv("APPDATA");
  return base ? pathToUtf8(u8path(base) / "mcrt" / "ui_sounds.txt") : std::string();
}
void App::loadUiSounds() {
  std::ifstream in(u8path(uiSoundsFile()));
  std::string v;
  if (in && std::getline(in, v)) uiSounds_ = v != "0";
}
void App::saveUiSounds() const {
  const std::string f = uiSoundsFile();
  if (f.empty()) return;
  std::error_code ec;
  fs::create_directories(u8path(f).parent_path(), ec);
  std::ofstream(u8path(f)) << (uiSounds_ ? "1" : "0") << "\n";
}
void App::saveHotkeys() const {
  const std::string f = hotkeysFile();
  if (f.empty()) return;
  const char* names[4] = {"save", "shot", "fast", "nav"};
  nlohmann::json j;
  for (int i = 0; i < 4; ++i) {
    const Hotkey& h = hotkeys_[size_t(i)];
    j[names[i]] = {{"key", h.key}, {"ctrl", h.ctrl}, {"shift", h.shift}, {"alt", h.alt}};
  }
  std::error_code ec;
  fs::create_directories(u8path(f).parent_path(), ec);
  std::ofstream(u8path(f)) << j.dump(2);
}
bool App::hotkeyPressed(int action) const {
  const Hotkey& h = hotkeys_[size_t(action)];
  if (h.key == 0) return false;
  const ImGuiIO& io = ImGui::GetIO();
  return io.KeyCtrl == h.ctrl && io.KeyShift == h.shift && io.KeyAlt == h.alt &&
         ImGui::IsKeyPressed(ImGuiKey(h.key), false);
}
std::string App::hotkeyText(int action) const {
  const Hotkey& h = hotkeys_[size_t(action)];
  if (h.key == 0) return "sin asignar";
  std::string s;
  if (h.ctrl) s += "Ctrl+";
  if (h.alt) s += "Alt+";
  if (h.shift) s += "Shift+";
  return s + ImGui::GetKeyName(ImGuiKey(h.key));
}

// Cada 5 minutos: <preset>_autosave_HH_MM.json junto al último preset manual, o en
// %APPDATA%/mcrt/autosave/<escena>_autosave_HH_MM.json si aún no se guardó ninguno a mano
void App::updateAutosave() {
  if (!autosave_ || !tracer_.hasScene()) return;
  const double now = glfwGetTime();
  if (now - lastAutosave_ < 300.0) return;
  lastAutosave_ = now;
  std::time_t t = std::time(nullptr);
  char suffix[32];
  std::strftime(suffix, sizeof(suffix), "_autosave_%H_%M", std::localtime(&t));
  fs::path path;
  if (!presetPath_.empty()) {
    path = u8path(presetPath_);
    path.replace_filename(pathToUtf8(path.stem()) + suffix + ".json");
  } else {
#ifdef _WIN32
    const char* base = std::getenv("APPDATA");
#else
    const char* base = std::getenv("HOME");
#endif
    fs::path dir = base ? u8path(base) / "mcrt" / "autosave" : fs::temp_directory_path() / "mcrt_autosave";
    std::error_code ec;
    fs::create_directories(dir, ec);
    path = dir / ((shotsStem_.empty() ? std::string("preset") : shotsStem_) + suffix + ".json");
  }
  std::string err;
  const std::string p = pathToUtf8(path);
  stats_.message = savePresetTo(p, err, true) ? "Autoguardado: " + p : "ERROR autoguardado: " + err;
}

// Guardado incremental: junto al preset actual, <nombre>_n.json con n siguiendo la secuencia
// ya existente en la carpeta (nunca sobrescribe). Si el actual ya termina en _n, sigue desde ahí.
std::string App::nextIncrementalPresetPath() const {
  const fs::path p = u8path(presetPath_);
  std::string stem = pathToUtf8(p.stem());
  std::string ext = pathToUtf8(p.extension());
  if (ext.empty()) ext = ".json";
  const size_t us = stem.rfind('_');
  if (us != std::string::npos && us + 1 < stem.size() &&
      stem.find_first_not_of("0123456789", us + 1) == std::string::npos)
    stem = stem.substr(0, us);
  fs::path dir = p.parent_path();
  if (dir.empty()) dir = ".";
  long long next = 1;
  std::error_code ec;
  for (const auto& e : fs::directory_iterator(dir, ec)) {
    const std::string name = pathToUtf8(e.path().filename());
    const std::string prefix = stem + "_";
    if (name.rfind(prefix, 0) != 0) continue;
    if (name.size() <= prefix.size() + ext.size()) continue;
    if (name.compare(name.size() - ext.size(), ext.size(), ext) != 0) continue;
    const std::string digits = name.substr(prefix.size(), name.size() - prefix.size() - ext.size());
    if (digits.empty() || digits.size() > 9 ||
        digits.find_first_not_of("0123456789") != std::string::npos)
      continue;
    next = std::max(next, std::stoll(digits) + 1);
  }
  fs::path out = dir / (stem + "_" + std::to_string(next) + ext);
  while (fs::exists(out, ec)) out = dir / (stem + "_" + std::to_string(++next) + ext);
  return pathToUtf8(out);
}

void App::processUiRequests() {
  UiRequests r = requests_;
  requests_ = UiRequests{};
  if (r.openFile) {
    std::string p = openFileDialog(FileKind::Scene);
    if (!p.empty()) openFile(p);
  }
  if (r.openHdri) {
    std::string p = openFileDialog(FileKind::Hdri);
    if (!p.empty()) openFile(p);
  }
  if (r.openTexturePack) {
    std::string p = openFileDialog(FileKind::TexturePack);
    if (!p.empty()) settings_.texturePack = p;
  }
  if (r.refreshTexturePacks) packs_ = findTexturePacks(executableDir());
  if (r.frameScene && tracer_.hasScene()) {  // con Smooth View
    Camera to = camera_;
    to.frame(tracer_.sceneInfo().boundsMin, tracer_.sceneInfo().boundsMax, cameraFloorY(settings_));
    startCameraAnim(to);
  }
  if (r.resetAccumulation) needReset_ = true;
  if (r.savePreset || r.savePresetAs) {
    std::string p;
    if (!r.savePresetAs && !presetPath_.empty()) {
      // Ctrl+S sobre un archivo ya guardado: directo, sin diálogo. Incremental escribe
      // <nombre>_n.json; sin el checkbox, sobrescribe el mismo archivo.
      p = incrementalSave_ ? nextIncrementalPresetPath() : presetPath_;
    } else {
      if (walk_.active) setWalk(false, false);  // el diálogo necesita el cursor libre
      p = saveFileDialog(FileKind::Preset, "preset.json");
    }
    std::string err;
    if (!p.empty()) {
      stats_.message = savePresetTo(p, err) ? "Preset guardado (con " + std::to_string(shots_.size()) + " tomas): " + p
                                            : "ERROR: " + err;
      if (stats_.message.rfind("ERROR", 0) != 0) {
        presetPath_ = p;
        if (uiSounds_) playUiSound(UiSound::Writing);  // solo guardado manual, no autoguardado
      }
    }
  }
  if (r.loadPreset) {
    std::string p = openFileDialog(FileKind::Preset);
    std::string err;
    if (!p.empty()) {
      stats_.message = loadPresetFrom(p, err) ? "Preset cargado (con " + std::to_string(shots_.size()) + " tomas): " + p
                                              : "ERROR: " + err;
      if (stats_.message.rfind("ERROR", 0) != 0) presetPath_ = p;
    }
    if (fast_.on) {  // el preset trae su calidad: el modo rápido la guarda y vuelve a aplicarse encima
      fast_.on = false;
      setFastMode(true);
    }
  }
  if (r.quickScreenshot && tracer_.hasScene()) pendingQuickShot_ = pathToUtf8(u8path(picturesDir()) / timestampName("mcrt_captura_"));
  if (r.cancelExport) cancelExport();
  if (!pendingBatchQueue_.empty() && tracer_.hasScene() && !export_.active && !shotBatch_.active) {
    std::vector<size_t> queue = std::move(pendingBatchQueue_);
    pendingBatchQueue_.clear();
    std::string p = saveFileDialog(FileKind::Png, pathToUtf8(u8path(picturesDir()) / timestampName("mcrt_render_")));
    if (!p.empty()) startShotExportBatch(p, shotPicker_.w, shotPicker_.h, shotPicker_.samples, queue);
  }
  if (r.exportPng && tracer_.hasScene() && !export_.active && !shotBatch_.active) {
    uint32_t w = settings_.exportWidth > 0 ? uint32_t(settings_.exportWidth) : view_.outputSize.width;
    uint32_t h = settings_.exportHeight > 0 ? uint32_t(settings_.exportHeight) : view_.outputSize.height;
    if (shots_.size() > 1) {
      // Popup de selección (todas por defecto, arrastrar para pintar); al confirmar pide la ruta
      shotPicker_.selected.assign(shots_.size(), char(1));
      shotPicker_.painting = false;
      shotPicker_.w = w;
      shotPicker_.h = h;
      shotPicker_.samples = uint32_t(settings_.exportSamples);
      shotPicker_.open = true;
    } else {
      std::string p = saveFileDialog(FileKind::Png, pathToUtf8(u8path(picturesDir()) / timestampName("mcrt_render_")));
      if (!p.empty()) startExport(p, w, h, uint32_t(settings_.exportSamples));
    }
  }
}

// ---------------------------------------------------------------------------------------------
void App::updateEnvironment() {
  std::string want = settings_.useHdri ? resolveEnvironmentPath(executableDir(), settings_.hdri) : std::string();
  if (want == loadedHdri_) return;
  if (want.empty()) {
    tracer_.setEnvironment(nullptr);
  } else {
    EnvironmentData env;
    std::string err;
    if (loadEnvironmentHdr(want, env, err)) {
      tracer_.setEnvironment(&env);
      stats_.message = "HDRI: " + pathToUtf8(u8path(want).filename()) + " (" + std::to_string(env.width) + "x" +
                       std::to_string(env.height) + ")";
    } else {
      stats_.message = "ERROR: " + err;
      settings_.useHdri = false;
      tracer_.setEnvironment(nullptr);
      want.clear();
    }
  }
  loadedHdri_ = want;
  needReset_ = true;
}

static uint64_t toMiB(uint64_t bytes) { return bytes >> 20; }

bool App::startExport(const std::string& path, uint32_t w, uint32_t h, uint32_t samples, int passes) {
  setFastMode(false);  // el PNG con la calidad de verdad, no la de la vista previa rápida
  w = std::clamp(w, 16u, 3840u);
  h = std::clamp(h, 16u, 2160u);
  const VkExtent2D size{w, h};
  const std::string sizeText = std::to_string(w) + "x" + std::to_string(h);
  // Mundo esférico: el PNG no puede salir mitad plano mitad curvado; si sus shaders aún se compilan, se espera
  if (settings_.curvedWorld) tracer_.waitCurvePipelines();
  // OptiX pasa al tamaño del PNG. Lo que libera el tamaño anterior no se descuenta: medido, no todo
  // vuelve al momento (de 436 MiB a tamaño de ventana se recuperaron 348).
  const bool useOptix = settings_.optixDenoiser && optix_.available();
  const VkExtent2D optixNow = optix_.size();
  const bool optixGrows = useOptix && (optixNow.width != w || optixNow.height != h);

  ExportMemoryInput in;
  in.targetReduced = PathTracer::estimateTargetBytes(size, size, RestirMemory::Reduced);
  in.targetOff = PathTracer::estimateTargetBytes(size, size, RestirMemory::Off);
  in.optixExtra = optixGrows ? optix_.bytesFor(size) : 0;
  in.freeBytes = ctx_.freeDeviceMemory();
  in.restirWanted = settings_.restir && settings_.emissivesEnabled;
  in.sceneHasLights = tracer_.hasEmissiveLights();
  const ExportMemoryPlan plan = planExportMemory(in);
  std::printf("[export] %s: necesita ~%llu MiB (OptiX +%llu MiB), libres %llu MiB; %s\n", sizeText.c_str(),
              (unsigned long long)toMiB(plan.needBytes), (unsigned long long)toMiB(in.optixExtra),
              (unsigned long long)toMiB(in.freeBytes), plan.restirNote.c_str());
  // PARA CLAUDE (bug de Bryan, 2026-12-21): heapBudget de VK_EXT_memory_budget es una
  // estimación, no VRAM libre real: tras una exportación 4K el presupuesto se acerca al uso
  // actual (target liberado + OptiX retenido) y el plan rechazaba todas las tomas siguientes
  // del lote sin intentar asignar, aunque la primera idéntica sí cupo. El plan ya no bloquea:
  // se intenta crear el target (sin ReSTIR si el plan no lo veía caber) y solo se falla si
  // vkAllocateMemory falla de verdad, que createTarget ya limpia y reporta abajo.
  std::string budgetWarning;
  if (!plan.fits) {
    budgetWarning = "AVISO: el presupuesto de VRAM estima ~" + formatGB(in.freeBytes) + " libres y la exportación " +
                    sizeText + " necesita ~" + formatGB(plan.needBytes) +
                    "; se intenta igualmente sin ReSTIR.";
    std::printf("[export] %s\n", budgetWarning.c_str());
  }

  export_.vramBefore = ctx_.deviceMemoryUsage();
  try {
    VkThrowScope throwOnFailure;
    tracer_.createTarget(export_.target, size, size, plan.restir);
  } catch (const VkError& e) {  // createTarget ya liberó lo que llegó a reservar
    stats_.message = "ERROR: Sin memoria de GPU al preparar la exportación " + sizeText + " (" + e.what() +
                     "). Necesitaba ~" + formatGB(plan.needBytes) +
                     (in.freeBytes ? " y había " + formatGB(in.freeBytes) + " libres" : std::string()) +
                     ". Baja la resolución, desactiva OptiX o cierra otras apps que usen la GPU.";
    std::printf("%s\n[export] VRAM del proceso: antes %llu MiB, tras el fallo %llu MiB\n", stats_.message.c_str(),
                (unsigned long long)toMiB(export_.vramBefore), (unsigned long long)toMiB(ctx_.deviceMemoryUsage()));
    return false;
  }
  // Pases para el PSD: solo si su buffer cabe (con margen); si no, el PNG sale igual y se dice por qué
  export_.passNote.clear();
  export_.psdPath.clear();
  if (passes < 0 ? settings_.exportPasses : passes != 0) {
    const uint64_t pb = PathTracer::passBytes(size), freeNow = ctx_.freeDeviceMemory();
    std::string perr;
    if (freeNow < pb + (256ull << 20)) {
      export_.passNote = "los pases necesitan ~" + formatGB(pb) + " de VRAM y hay " + formatGB(freeNow) + " libres";
    } else {
      try {
        VkThrowScope throwOnFailure;
        if (!tracer_.enablePasses(export_.target, true, perr)) export_.passNote = perr;
      } catch (const VkError& e) {
        export_.passNote = std::string("sin VRAM para los pases (") + e.what() + ")";
      }
    }
  } else {
    export_.passNote = "desactivado";
  }
  export_.active = true;
  export_.cancelled = false;
  // Recomposición post render (opt-in): sin ella, un solo trace físico y sin capa slider.
  export_.twoPhase = export_.target.passes.buffer && settings_.lensRadius() > 0.0f && settings_.dofRecompose;
  export_.phase = 0;
  export_.finalLinear.clear();
  export_.pngMessage.clear();
  export_.traceGpuMs = 0;
  export_.preGpuMs = 0;
  export_.startWall = glfwGetTime();
  export_.samplesDone = 0;
  export_.total = std::max(1u, samples);
  export_.path = path;
  export_.restirNote = plan.restirNote;
  export_.vramEstimate = plan.needBytes;
  std::printf("[export] VRAM del proceso: antes %llu MiB, con el target %llu MiB\n",
              (unsigned long long)toMiB(export_.vramBefore), (unsigned long long)toMiB(ctx_.deviceMemoryUsage()));
  stats_.message = "Exportando " + sizeText + " a " + std::to_string(export_.total) + " spp... " + plan.restirNote +
                   (budgetWarning.empty() ? std::string() : ". " + budgetWarning);
  return true;
}

void App::finishExport() {
  RenderTarget& t = export_.target;
  PostSource src = PostSource::Accumulated;
  std::string optixNote;
  uint64_t vramPeak = ctx_.deviceMemoryUsage();
  const double finishStart = glfwGetTime();
  double optixWallMs = 0;
  // Nerd statistics: desglose de post/guardado por fases (reloj de pared)
  double postGpuWallMs = 0, psdExrWallMs = 0;
  SaveTimings saveTimings;
  bool optixUsed = false;
  bool pngSaved = false;
  // PARA CLAUDE (2026-12-21, crash de Bryan): la consola moria tras crear el target 4K, sin
  // decir en que etapa. Cada etapa se anuncia con fflush para que el ultimo log sea el culpable.
  auto stage = [](const char* what) {
    std::printf("[export] %s\n", what);
    std::fflush(stdout);
  };
  try {
    VkThrowScope throwOnFailure;
    if (settings_.optixDenoiser && optix_.available()) {
      stage("OptiX a tamaño de exportación...");
      // Sin memoria para OptiX a este tamaño se guarda sin denoiser, y se dice
      if (optix_.ensureSize(t.renderSize)) {
        Camera cam = camera_;
        cam.fovY = settings_.fov;
        VkCommandBuffer cmd = ctx_.beginOneTime();
        tracer_.recordOptixPack(cmd, t, cam.view(), optix_.colorBuffer(), optix_.albedoBuffer(), optix_.normalBuffer());
        ctx_.endOneTime(cmd);
        vramPeak = std::max(vramPeak, ctx_.deviceMemoryUsage());
        const double optixStart = glfwGetTime();
        const bool optixOk = optix_.denoise();
        optixWallMs = (glfwGetTime() - optixStart) * 1000.0;
        if (optixOk) {
          optixUsed = true;
          cmd = ctx_.beginOneTime();
          tracer_.recordCopyOptixOutput(cmd, t, optix_.outputBuffer());
          ctx_.endOneTime(cmd);
          src = PostSource::Optix;
        }
      }
      if (src != PostSource::Optix) optixNote = ". AVISO: PNG sin OptiX: " + optix_.status();
      optixValid_ = false;  // los buffers de OptiX se reutilizarán para el viewport
    }
    stage("post...");
    const double postStart = glfwGetTime();
    VkCommandBuffer cmd = ctx_.beginOneTime();
    tracer_.recordPost(cmd, t, makePostParams(settings_, src), src, makeBloomParams(settings_));
    ctx_.endOneTime(cmd);
    postGpuWallMs = (glfwGetTime() - postStart) * 1000.0;
    std::string err, jpgPath, jpgErr;
    // Nombre quemado solo en PNG/JPG (preselección); los pases PSD/EXR salen limpios.
    const std::string shotLabel =
        settings_.exportShotName && activeShot_ >= 0 && activeShot_ < int(shots_.size())
            ? shots_[size_t(activeShot_)].name
            : std::string();
    auto savePng = [&]() {
      return saveImagePngAndJpg(ctx_, t.ldr, export_.path, err, exportMetadata(), jpgPath, jpgErr, true,
                                shotLabel, DitherMode(int(settings_.exportDither)), &saveTimings);
    };
    auto pngMessage = [&](bool saved) {
      return saved ? std::string(jpgPath.empty() ? "PNG exportado" : "PNG y JPG exportados") + " (" +
                         std::to_string(export_.total) + " spp" + (src == PostSource::Optix ? ", OptiX" : "") +
                         "): " + export_.path +
                         (jpgPath.empty() ? ". JPG no exportado: " + jpgErr + ". " : ", " + jpgPath + ". ") +
                         export_.restirNote + optixNote
                   : "ERROR: " + err;
    };
    if (export_.twoPhase && export_.phase == 0) {
      // Fase 0: trace fisico con lente. PNG/JPG identicos a la preview (mismo camino que sin
      // pases) y lineal capturado para la capa "DOF final". Luego fase 1 estenopeica.
      export_.finalLinear = captureCompositeLinear(ctx_, t, makePostParams(settings_, src));
      stage("guardando PNG/JPG (fase 0)...");
      const bool saved = savePng();
      pngSaved = saved;
      export_.pngMessage = pngMessage(saved);
      std::printf("%s\n[export] fase 1/2: pases nitidos estenopeicos (%u spp)\n", export_.pngMessage.c_str(),
                  export_.total);
      if (!saved) {  // sin PNG no tiene sentido seguir: se cierra como error
        stats_.message = export_.pngMessage;
      } else {
        t.accumulated = 0;
        export_.samplesDone = 0;
        export_.phase = 1;
        stats_.message = "PNG con DOF físico guardado; trazando pases nítidos para PSD/EXR...";
        return;  // export_ sigue activo; finishExport se vuelve a llamar al completar la fase 1
      }
    } else {
      // PARA CLAUDE (2026-12-21, crash de Bryan): el PNG se guarda ANTES que los pases. Antes
      // iba despues y un fallo en PSD/EXR a 4K (RAM) cerraba la app sin guardar el render.
      if (!export_.twoPhase) {
        stage("guardando PNG/JPG...");
        pngSaved = savePng();
        export_.pngMessage = pngMessage(pngSaved);
        std::printf("%s\n", export_.pngMessage.c_str());
        std::fflush(stdout);
      } else pngSaved = true;
      PassCheck pc;
      std::string perr;
      bool psdOk = false, passesTried = false;
      if (t.passes.buffer) {
        stage("exportando pases PSD/EXR...");
        passesTried = true;
        const std::string psd = passesPsdPath(export_.path), exr = passesExrPath(export_.path);
        const double psdStart = glfwGetTime();
        psdOk = exportPassesPsd(ctx_, tracer_, t, makePostParams(settings_, src),
                                PassCamera{settings_.focusDistance, settings_.fov, settings_.lensRadius(),
                                           settings_.apertureRatio, camera_.right(),
                                           glm::normalize(glm::cross(camera_.right(), camera_.forward())),
                                           camera_.forward()},
                                psd, exr, pc, perr,
                                export_.twoPhase ? &export_.finalLinear : nullptr);
        psdExrWallMs = (glfwGetTime() - psdStart) * 1000.0;
        if (psdOk) export_.psdPath = psd;
      }
      stats_.message = export_.pngMessage;
      if (stats_.message.rfind("ERROR", 0) != 0) {
        if (passesTried) {
          const std::string psd = passesPsdPath(export_.path), exr = passesExrPath(export_.path);
          if (psdOk) {
            stats_.message += ". PSD y EXR con pases" +
                              std::string(pc.optix ? " (+ capas de OptiX)" : " (sin denoiser)") + ": " + psd +
                              ", " + exr + "; look para Krita/OCIO: " + exr.substr(0, exr.size() - 4) + ".ocio";
            std::printf("[export] pases: suma vs imagen, error relativo %.3g; look .cube vs PNG: máx %.1f, media %.2f "
                        "niveles%s%s\n",
                        pc.relErr, pc.lookLutMax, pc.lookLutMean, pc.optix ? ", con OptiX (+/-)" : "",
                        pc.bloom ? ", con bloom" : "");
          } else {
            stats_.message += ". PSD/EXR no exportados: " + perr;
          }
        } else if (export_.passNote != "desactivado") {
          stats_.message += ". PSD/EXR no exportados: " + export_.passNote;
        }
      }
    }
  } catch (const VkError& e) {
    stats_.message = std::string("ERROR: Sin memoria de GPU al terminar la exportación (") + e.what() +
                     (pngSaved ? "); el PNG sí quedó guardado: " + export_.path
                               : "); no se guardó el PNG. Baja la resolución, desactiva OptiX o cierra otras apps que usen la GPU.");
  } catch (const std::exception& e) {
    // PARA CLAUDE (2026-12-21): bad_alloc en pases PSD/EXR a 4K cerraba la app sin mensaje.
    stats_.message = std::string("ERROR: fallo al terminar la exportación (") + e.what() +
                     (pngSaved ? "); el PNG sí quedó guardado: " + export_.path
                               : "); no se guardó el PNG.");
    std::fprintf(stderr, "[export] excepcion: %s\n", e.what());
  }
  std::printf("%s\n", stats_.message.c_str());
  {  // Nerd statistics del render exportado (antes de liberar el target: desglose en el pico)
    UiStats::Nerd& n = lastExportNerd_;
    n = UiStats::Nerd{};
    n.hasExport = true;
    n.expW = t.outputSize.width;
    n.expH = t.outputSize.height;
    n.expSpp = t.accumulated;
    n.expBounces = settings_.maxBounces;
    n.traceGpuMs = export_.traceGpuMs;
    n.preGpuMs = export_.preGpuMs;
    n.optixWallMs = optixWallMs;
    n.optixUsed = optixUsed;
    n.postGpuWallMs = postGpuWallMs;
    n.readbackWallMs = saveTimings.readbackMs;
    n.quantizeWallMs = saveTimings.quantizeMs;
    n.pngJpgWallMs = saveTimings.pngMs + saveTimings.jpgMs;
    n.psdExrWallMs = psdExrWallMs;
    n.postWallMs = (glfwGetTime() - finishStart) * 1000.0 - optixWallMs;
    n.totalWallMs = export_.startWall ? (glfwGetTime() - export_.startWall) * 1000.0 : 0;
    const VramBreakdown vb = vramBreakdown();
    for (int i = 0; i < 8; ++i) n.expVramBytes[i] = vb.bytes[i];
    n.expVramTotal = vb.total;
  }
  tracer_.destroyTarget(t);
  export_.active = false;
  // PARA CLAUDE (2026-12-21, pedido de Bryan): pluck al terminar cada render guardado.
  // Si es la ultima toma del lote se omite: ahi suena el nivel-up de fin de lote en
  // continueShotExportBatch. Sin PNG guardado no suena nada.
  if (pngSaved && uiSounds_ && !(shotBatch_.active && shotBatch_.next >= shotBatch_.queue.size()))
    playUiSound(UiSound::RenderDone);
  std::printf("[export] VRAM del proceso: antes %llu MiB, pico %llu MiB, después %llu MiB (estimado +%llu MiB)\n",
              (unsigned long long)toMiB(export_.vramBefore), (unsigned long long)toMiB(vramPeak),
              (unsigned long long)toMiB(ctx_.deviceMemoryUsage()), (unsigned long long)toMiB(export_.vramEstimate));
}

// Exportación cancelada: la última franja encolada puede seguir en la GPU; se espera a la cola
// antes de liberar el target (a diferencia de finishExport, aquí no hay submits que la ordenen).
// PARA CLAUDE: si cancelar se siente lento en renders 4K es este wait; la franja es de ~14 ms,
// así que debería ser imperceptible. No se guarda PNG parcial a propósito.
void App::abortExport() {
  vkQueueWaitIdle(ctx_.queue);
  tracer_.destroyTarget(export_.target);
  export_.active = false;
  export_.cancelled = false;
  std::printf("[export] cancelado a %u/%u spp: %s\n", export_.samplesDone, export_.total, export_.path.c_str());
}

void App::readChunkTimes(int slot) {
  ChunkInfo& c = chunkInfo_[slot];
  if (c.rows == 0) return;
  const float ms = tracer_.lastTraceMs(uint32_t(slot) * 2u);
  const float pre = c.begin ? tracer_.lastTraceMs(uint32_t(slot) * 2u + 1u) : 0.0f;
  if (ms >= 0.0f) {
    float& rowMs = c.exportJob ? rowMsExport_ : rowMsView_;
    const float per = ms / float(c.rows);
    rowMs = rowMs > 0.0f ? rowMs * 0.7f + per * 0.3f : per;
  }
  if (c.begin && pre >= 0.0f && !c.exportJob) preMsView_ = preMsView_ > 0.0f ? preMsView_ * 0.7f + pre * 0.3f : pre;
  if (c.exportJob) {  // nerd statistics: ms GPU exactos por timestamps
    if (ms >= 0.0f) export_.traceGpuMs += ms;
    if (c.begin && pre >= 0.0f) export_.preGpuMs += pre;
  }
  if (!c.exportJob) {
    if (c.begin) viewGpuAcc_ = 0.0f;
    viewGpuAcc_ += std::max(ms, 0.0f) + std::max(pre, 0.0f);
    if (c.endsFrame)
      stats_.traceMs = stats_.traceMs > 0.0f ? stats_.traceMs * 0.8f + viewGpuAcc_ * 0.2f : viewGpuAcc_;
  }
  c = ChunkInfo{};
}

// Graba y envía la siguiente franja de trazado (sin esperarla): la GPU la procesa mientras la CPU
// prepara la vuelta siguiente del bucle, que presentará lo que deje
void App::queueTraceChunk(const FrameInputs& fi, bool dlssActive, bool optixActive, uint64_t h) {
  const bool exporting = export_.active;
  const uint32_t maxS = uint32_t(std::max(0, settings_.maxSamples));
  const bool startExport = !slices_.active && exporting && !export_.cancelled && export_.samplesDone < export_.total;
  const bool startView = !slices_.active && !exporting && tracer_.hasScene() &&
                         (maxS == 0 || view_.accumulated < maxS || needReset_);
  if (!slices_.active && !startExport && !startView) {
    if (!exporting) {  // nada que trazar: los cambios de ajustes ya están vistos
      lastHash_ = h;
      lastCamera_ = camera_;
      needReset_ = false;
      dlssWasActive_ = dlssActive;
    }
    return;
  }

  // Empezar un frame reescribe sus uniforms y descriptores: la franja encolada debe haber terminado
  // (la valla de la presentación recién enviada va detrás de ella en la cola)
  if (startExport || startView) VK_CHECK(vkWaitForFences(ctx_.device, 1, &frameFence_, VK_TRUE, UINT64_MAX));

  traceSlot_ ^= 1;  // el otro buffer ya terminó (lo cubría la valla esperada al empezar la vuelta)
  const VkCommandBuffer cmd = cmdTraceSlot_[traceSlot_];
  const uint32_t q = uint32_t(traceSlot_) * 4u;
  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  VK_CHECK(vkResetCommandBuffer(cmd, 0));
  VK_CHECK(vkBeginCommandBuffer(cmd, &bi));
  // La presentación anterior puede seguir leyendo lo que esta franja escribe (post, DLSS); si
  // solo copió la imagen final y dibujó la UI, la franja no tiene que esperarla
  if (presentReadsTrace_) memoryBarrier(cmd);

  bool begun = false;
  if (startExport) {
    FrameInputs fe = fi;
    fe.aspect = float(export_.target.outputSize.width) / float(export_.target.outputSize.height);
    fe.accumulate = true;
    fe.useJitter = false;
    fe.jitter = glm::vec2(0.0f);
    const uint32_t batch = std::min(export_.total - export_.samplesDone, std::max(1u, uint32_t(settings_.samplesPerFrame) * 2u));
    fe.samplesPerFrame = int(batch);
    gpu::FrameUniforms fue = makeFrameUniforms(fe);
    fue.prevViewProj = fue.viewProj;
    // PARA CLAUDE (2026-12-21, Bryan): solo la fase 1 de la recomposicion traza ESTENOPEICA
    // (pases nitidos; el jitter de lente emborronaba todas las capas). Sin recomposicion hay
    // un solo trace fisico: PNG identico a la preview y pases con el DOF horneado.
    if (export_.twoPhase && export_.phase == 1) fue.camPos.w = 0.0f;  // solo la fase de pases nítidos
    tracer_.recordTimestamp(cmd, q + 2);
    tracer_.recordTraceBegin(cmd, export_.target, fue);
    tracer_.recordTimestamp(cmd, q + 3);
    slices_ = TraceSlices{};
    slices_.active = true;
    slices_.exportJob = true;
    slices_.exportBatch = batch;
    begun = true;
  } else if (startView) {
    // Frame nuevo de la vista con la cámara y los ajustes de ahora (los cambios durante un frame
    // se aplican en el siguiente)
    const bool dlssReset = needReset_ && (dlssActive != dlssWasActive_ || h != lastHash_);
    if (h != lastHash_) tracer_.resetSharc();  // luz o materiales distintos: la caché ya no vale
    if (needReset_) {
      view_.accumulated = 0;
      optixValid_ = false;
      optixLastSamples_ = 0;
      viewFramesShown_ = 0;
    }
    gpu::FrameUniforms fu = makeFrameUniforms(fi);
    if (frameCounter_ == 0) fu.prevViewProj = fu.viewProj;
    tracer_.recordTimestamp(cmd, q + 2);
    tracer_.recordTraceBegin(cmd, view_, fu);
    tracer_.recordTimestamp(cmd, q + 3);
    slices_ = TraceSlices{};
    slices_.active = true;
    slices_.viewGen = viewGen_;
    slices_.dlss = dlssActive;
    slices_.dlssReset = dlssReset;
    slices_.cam = camera_;
    slices_.cam.fovY = settings_.fov;
    slices_.aspect = fi.aspect;
    slices_.jitter = fi.jitter;
    prevViewProj_ = fu.viewProj;
    lastHash_ = h;
    lastCamera_ = camera_;
    needReset_ = false;
    dlssWasActive_ = dlssActive;
    begun = true;
  }

  ChunkInfo& info = chunkInfo_[traceSlot_];
  info = ChunkInfo{};
  info.begin = begun;
  info.exportJob = slices_.exportJob;
  RenderTarget& tgt = slices_.exportJob ? export_.target : view_;
  if (slices_.active && tracer_.traceInProgressValid(tgt)) {
    const uint32_t H = tgt.renderSize.height;
    const float rowMs = slices_.exportJob ? rowMsExport_ : rowMsView_;
    // Filas que caben en el presupuesto (múltiplo de 8: el tamaño del grupo de trabajo)
    // (la primera franja de un frame va con sus pases previos: SHaRC, ReSTIR)
    const float budget = slices_.exportJob
                             ? kExportSliceBudgetMs  // ver nota PARA CLAUDE en App.h (resto entre franjas)
                             : std::max(kSliceBudgetMs - (begun ? preMsView_ : 0.0f), 2.0f);
    uint32_t rows = rowMs > 0.0f ? uint32_t(budget / rowMs) : 64u;
    rows = std::max(8u, rows / 8u * 8u);
    rows = std::min(rows, H - slices_.nextRow);
    const bool lastSlice = slices_.nextRow + rows >= H;
    tracer_.recordTimestamp(cmd, q + 0);
    tracer_.recordTraceRows(cmd, tgt, slices_.nextRow, rows, lastSlice);
    tracer_.recordTimestamp(cmd, q + 1);
    info.rows = rows;
    slices_.nextRow += rows;
    if (slices_.nextRow >= H) {  // última franja: el frame está completo
      tracer_.finishTrace(tgt);
      slices_.active = false;
      info.endsFrame = true;
      if (slices_.exportJob) {
        export_.samplesDone += slices_.exportBatch;
      } else {
        // La próxima vuelta lo presenta (DLSS, OptiX, post) cuando esta franja haya terminado
        finished_ = FinishedView{};
        finished_.pending = true;
        finished_.dlss = slices_.dlss;
        finished_.dlssReset = slices_.dlssReset;
        finished_.viewGen = slices_.viewGen;
        finished_.cam = slices_.cam;
        finished_.aspect = slices_.aspect;
        finished_.jitter = slices_.jitter;
        finished_.optixDue = optixActive && view_.accumulated >= 64u &&
                             (view_.accumulated - optixLastSamples_ >=
                                  uint32_t(std::max(32, settings_.optixEveryNFrames)) ||
                              (maxS && view_.accumulated >= maxS) || !optixValid_);
        if (finished_.optixDue)
          tracer_.recordOptixPack(cmd, view_, finished_.cam.view(), optix_.colorBuffer(), optix_.albedoBuffer(),
                                  optix_.normalBuffer());
      }
    }
  } else {
    slices_.active = false;  // la escena o el destino dejaron de valer
  }
  VK_CHECK(vkEndCommandBuffer(cmd));
  VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  si.commandBufferCount = 1;
  si.pCommandBuffers = &cmd;
  VK_CHECK(vkQueueSubmit(ctx_.queue, 1, &si, VK_NULL_HANDLE));
  chunkQueued_ = true;
}

void App::renderFrame() {
  // La presentación anterior terminó, y con ella todo lo enviado antes; la franja encolada después
  // de ella puede seguir en marcha
  VK_CHECK(vkWaitForFences(ctx_.device, 1, &frameFence_, VK_TRUE, UINT64_MAX));
  readChunkTimes(traceSlot_ ^ 1);
  if (!chunkQueued_) readChunkTimes(traceSlot_);  // sin franja nueva desde entonces: también terminó
  chunkQueued_ = false;

  // Resultados de la vuelta anterior
  if (pickRequested_) {
    pickRequested_ = false;
    PathTracer::ProbeHit hit;
    std::string perr;
    char buf[160];
    if (focusAtImagePoint(pickU_, pickV_, hit, perr)) {
      std::snprintf(buf, sizeof(buf), "Enfoque fijo en %s a %.1f bloques (lo sigue al mover la cámara)",
                    focusBlock_.c_str(), hit.depth);
      stats_.message = buf;
    } else {
      stats_.message = "Enfoque sin cambios: " + perr;
    }
  }
  if (!pendingQuickShot_.empty() && view_.valid()) {
    std::string err;
    stats_.message = saveImagePng(ctx_, view_.ldr, pendingQuickShot_, err) ? "Captura: " + pendingQuickShot_ : err;
    pendingQuickShot_.clear();
  }

  // La imagen de render antes de adquirir el swapchain: si no cabe, este frame no se dibuja
  if (!ensureViewTarget()) return;

  // Un frame a medias deja de valer si su imagen se recreó, si cambió la escena (sus descriptores
  // apuntan a lo que ya no existe) o si se canceló la exportación
  if (slices_.active) {
    RenderTarget& tgt = slices_.exportJob ? export_.target : view_;
    const bool stale = slices_.exportJob ? !export_.active : slices_.viewGen != viewGen_;
    if (stale || !tracer_.traceInProgressValid(tgt)) {
      slices_.active = false;
      if (!slices_.exportJob) needReset_ = true;
    }
  }
  if (finished_.pending && (finished_.viewGen != viewGen_ || !tracer_.hasScene())) finished_.pending = false;

  uint32_t imageIndex = 0;
  VkResult ar = vkAcquireNextImageKHR(ctx_.device, swap_.handle, UINT64_MAX, acquireSem_, VK_NULL_HANDLE, &imageIndex);
  if (ar == VK_ERROR_OUT_OF_DATE_KHR) {
    swapDirty_ = true;
    return;
  }
  VK_CHECK(vkResetFences(ctx_.device, 1, &frameFence_));

  // Tamaños: salida = ventana, render = ventana * escala (ver ensureViewTarget)
  const VkExtent2D os = view_.outputSize, rs = view_.renderSize;

  // DLSS-RR y OptiX reservan su memoria al activarse: se apunta lo que ocupan (calibra denoiserBytes)
  const uint64_t usageBefore = ctx_.deviceMemoryUsage();
  bool dlssActive = settings_.dlssRR && dlss_.available() && tracer_.hasScene() && dlss_.ensureFeature(rs, os, settings_.dlssPreset);
  bool optixActive = settings_.optixDenoiser && optix_.available() && tracer_.hasScene() &&
                     optix_.ensureSize(rs);
  if (const uint64_t usageAfter = ctx_.deviceMemoryUsage(); usageAfter > usageBefore + (16ull << 20))
    std::printf("[vram] %s %ux%u: +%.0f MB\n", dlssActive ? "DLSS-RR" : "OptiX", rs.width, rs.height,
                double(usageAfter - usageBefore) / double(1 << 20));
  stats_.dlssActive = dlssActive;
  stats_.optixActive = optixActive;

  updateFocusPoint();  // antes del hash: la distancia de un enfoque fijo sigue a la cámara
  uint64_t h = settings_.renderHash();
  if (h != lastHash_ || !(camera_ == lastCamera_)) needReset_ = true;
  // Mundo esférico: el frame en que sus pipelines (compilados en segundo plano) pasan a usarse, la
  // imagen deja de ser plana
  if (tracer_.pollCurvePipelines(settings_.curvedWorld)) needReset_ = true;
  // DLSS encendido/apagado a mitad de frame: se trazó con el otro modo (jitter, acumulación)
  if (slices_.active && !slices_.exportJob && slices_.dlss != dlssActive) {
    slices_.active = false;
    needReset_ = true;
  }

  FrameInputs fi;
  fi.settings = &settings_;
  fi.camera = camera_;
  fi.aspect = float(os.width) / float(os.height);
  fi.accumulate = true;  // PARA CLAUDE (2026-12-21, Bryan): acumular siempre y, convergida (>=64 spp), preview con la misma fuente que la exportacion (OptiX/acumulado); DLSS-RR solo en movimiento. Ojo: la diferencia de color medida (preview = PNG x1.333, slider SDR de Windows sin efecto en la ventana) no era la fuente (OptiX a 831 spp, DLSS apagado, mismo post): era la presentacion HDR del swapchain; ver la nota SDR en VulkanContext.h/.cpp.
  fi.useJitter = dlssActive;
  fi.jitter = dlssActive ? haltonJitter(view_.frameIndex) : glm::vec2(0.0f);
  fi.samplesPerFrame = settings_.samplesPerFrame;
  fi.prevViewProj = prevViewProj_;
  fi.curveAtEye = walk_.active;
  fi.envLoaded = tracer_.hasEnvironment();
  fi.envDist = tracer_.environmentDistSize();
  if (tracer_.hasScene()) {
    fi.sceneMin = tracer_.sceneInfo().boundsMin;
    fi.sceneMax = tracer_.sceneInfo().boundsMax;
  }

  const bool exporting = export_.active;
  const double now = glfwGetTime();

  // ---- Presentación: lo que dejó la franja encolada + UI (en cada vuelta) ----
  const FinishedView fin = finished_;
  const bool viewFrameDone = fin.pending;
  finished_.pending = false;
  if (viewFrameDone) ++viewFramesShown_;  // con DLSS-RR no se acumula: capture_view cuenta frames
  bool copyOptix = false;
  if (viewFrameDone && fin.optixDue && optixActive) {
    VK_CHECK(vkQueueWaitIdle(ctx_.queue));  // el empaquetado OptiX va en esa franja
    if (optix_.denoise()) {
      optixValid_ = true;
      optixLastSamples_ = view_.accumulated;
      copyOptix = true;
    }
  }

  // La vista está al día: nada a medias ni un frame nuevo por empezar (ajustes o cámara cambiados)
  const bool imageCurrent = !viewFrameDone && !slices_.active && !exporting && !needReset_;
  if (imageCurrent) {
    // Nada que trazar (convergida): la imagen denoisada si la hay, si no la acumulada
    if (optixActive && optixValid_) lastSrc_ = PostSource::Optix;
    else if (!(dlssActive && lastSrc_ == PostSource::Dlss)) lastSrc_ = PostSource::Accumulated;
  }
  // Post: con un frame terminado, o si cambiaron sus ajustes (exposición, tonemapper... van al
  // momento). A mitad de un frame que reinició la acumulación no: la imagen acumulada mezcla filas
  // del frame nuevo con las del anterior.
  bool runPost = viewFrameDone || imageCurrent;
  if (!runPost) {  // a mitad de frame lastSrc_ no cambia en esta vuelta
    gpu::PostParams pp0 = makePostParams(settings_, lastSrc_);
    pp0.sdrWhiteScale = previewWhiteScale(swap_.scRgb);  // preview = PNG a cualquier posicion del slider SDR
    const gpu::BloomParams bp0 = makeBloomParams(settings_);
    const bool postChanged = std::memcmp(&pp0, &lastPost_, sizeof(pp0)) != 0 || std::memcmp(&bp0, &lastBloom_, sizeof(bp0)) != 0;
    const bool midResetFrame = slices_.active && !slices_.exportJob && lastSrc_ == PostSource::Accumulated && view_.accumulated == 0;
    runPost = postChanged && !midResetFrame;
  }
  runPost = runPost && tracer_.hasScene();
  // Solo si lee lo trazado espera a la franja en marcha; si no (copia de la imagen + UI) se presenta
  // sin esperarla
  presentReadsTrace_ = viewFrameDone || runPost;

  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  VK_CHECK(vkResetCommandBuffer(cmdPresent_, 0));
  VK_CHECK(vkBeginCommandBuffer(cmdPresent_, &bi));
  if (presentReadsTrace_) memoryBarrier(cmdPresent_);
  if (viewFrameDone) {
    PostSource src = PostSource::Accumulated;
    if (fin.dlss && dlssActive && view_.accumulated < 64u) {  // convergida: no gastar GPU en DLSS, manda OptiX/acumulado
      const float dlssMs = lastViewFrameTime_ > 0.0 ? float((now - lastViewFrameTime_) * 1000.0) : frameMs_;
      if (dlss_.evaluate(cmdPresent_, view_, fin.cam.view(), fin.cam.projection(fin.aspect), fin.jitter, fin.dlssReset, dlssMs))
        src = PostSource::Dlss;
    }
    if (copyOptix) tracer_.recordCopyOptixOutput(cmdPresent_, view_, optix_.outputBuffer());
    if (optixActive && optixValid_ && view_.accumulated >= 64u) src = PostSource::Optix;
    else if (src == PostSource::Dlss && view_.accumulated >= 64u && !optixActive)
      src = PostSource::Accumulated;  // convergida sin OptiX: acumulado, como la exportacion
    lastSrc_ = src;
  }
  if (runPost) {
    gpu::PostParams pp = makePostParams(settings_, lastSrc_);
    pp.sdrWhiteScale = previewWhiteScale(swap_.scRgb);
    const gpu::BloomParams bp = makeBloomParams(settings_);
    tracer_.recordPost(cmdPresent_, view_, pp, lastSrc_, bp);
    lastPost_ = pp;
    lastBloom_ = bp;
  }
  if (viewFrameDone) {
    if (lastViewFrameTime_ > 0.0) {
      const float ms = float((now - lastViewFrameTime_) * 1000.0);
      renderMs_ = renderMs_ > 0.0f ? renderMs_ * 0.8f + ms * 0.2f : ms;
    }
    lastViewFrameTime_ = now;
  } else if (imageCurrent) {
    lastViewFrameTime_ = 0.0;  // sin frames en marcha: el próximo intervalo no cuenta la espera
  }

  VkImage swapImg = swap_.images[imageIndex];
  transitionRaw(cmdPresent_, swapImg, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
  if (tracer_.hasScene()) {
    VkImageBlit blit{};
    blit.srcSubresource = blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.srcOffsets[1] = {int32_t(view_.outputSize.width), int32_t(view_.outputSize.height), 1};
    blit.dstOffsets[1] = {int32_t(swap_.extent.width), int32_t(swap_.extent.height), 1};
    vkCmdBlitImage(cmdPresent_, view_.ldr.image, VK_IMAGE_LAYOUT_GENERAL, swapImg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                   1, &blit, VK_FILTER_NEAREST);
  } else {
    VkClearColorValue c{{0.08f, 0.09f, 0.11f, 1.0f}};
    VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(cmdPresent_, swapImg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &c, 1, &range);
  }
  transitionRaw(cmdPresent_, swapImg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
  VkRenderingAttachmentInfo att{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
  att.imageView = swap_.views[imageIndex];
  att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  att.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
  att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
  ri.renderArea = {{0, 0}, swap_.extent};
  ri.layerCount = 1;
  ri.colorAttachmentCount = 1;
  ri.pColorAttachments = &att;
  vkCmdBeginRendering(cmdPresent_, &ri);
  ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), cmdPresent_);
  vkCmdEndRendering(cmdPresent_);

  // Captura automática de la ventana completa (UI incluida) para pruebas: con la imagen al día
  if (viewFrameDone || imageCurrent) ++frameCounter_;
  Buffer capture;
  bool capturing = !opts_.autoScreenshot.empty() && (viewFrameDone || imageCurrent) && frameCounter_ == opts_.autoFrames &&
                   !converter_.busy();
  if (capturing) {
    capture = createBuffer(ctx_, VkDeviceSize(swap_.extent.width) * swap_.extent.height * (swap_.scRgb ? 8 : 4), VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                           MemoryUsage::GpuToCpu);
    transitionRaw(cmdPresent_, swapImg, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {swap_.extent.width, swap_.extent.height, 1};
    vkCmdCopyImageToBuffer(cmdPresent_, swapImg, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, capture.buffer, 1, &region);
    transitionRaw(cmdPresent_, swapImg, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
  } else {
    transitionRaw(cmdPresent_, swapImg, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
  }
  VK_CHECK(vkEndCommandBuffer(cmdPresent_));

  VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
  VkSubmitInfo si2{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  si2.waitSemaphoreCount = 1;
  si2.pWaitSemaphores = &acquireSem_;
  si2.pWaitDstStageMask = &waitStage;
  si2.commandBufferCount = 1;
  si2.pCommandBuffers = &cmdPresent_;
  si2.signalSemaphoreCount = 1;
  si2.pSignalSemaphores = &swap_.renderDone[imageIndex];
  VK_CHECK(vkQueueSubmit(ctx_.queue, 1, &si2, frameFence_));

  VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
  pi.waitSemaphoreCount = 1;
  pi.pWaitSemaphores = &swap_.renderDone[imageIndex];
  pi.swapchainCount = 1;
  pi.pSwapchains = &swap_.handle;
  pi.pImageIndices = &imageIndex;
  VkResult pr = vkQueuePresentKHR(ctx_.queue, &pi);
  if (pr == VK_ERROR_OUT_OF_DATE_KHR || pr == VK_SUBOPTIMAL_KHR) swapDirty_ = true;

  // ---- Siguiente franja de trazado: queda encolada mientras la CPU prepara la próxima vuelta ----
  queueTraceChunk(fi, dlssActive, optixActive, h);

  if (capturing) {
    VK_CHECK(vkWaitForFences(ctx_.device, 1, &frameFence_, VK_TRUE, UINT64_MAX));
    std::vector<uint8_t> px(size_t(swap_.extent.width) * swap_.extent.height * 4);
    if (swap_.scRgb) {
      // FP16 lineal scRGB -> PNG de captura: deshacer W/80 y gamma, como el PNG.
      const auto* half = static_cast<const uint16_t*>(capture.mapped);
      const float inv = 80.0f / sdrWhiteNits();
      auto decode = [](uint16_t h) {
        const int sign = (h >> 15) & 1, exp = (h >> 10) & 31, frac = h & 1023;
        float v = exp == 0 ? frac / 1024.0f * 0.00006097555f
                  : exp == 31 ? 65504.0f
                              : (1.0f + frac / 1024.0f) * std::exp2(float(exp - 15));
        return sign ? -v : v;
      };
      for (size_t i = 0; i < px.size(); i += 4)
        for (int c = 0; c < 3; ++c) {
          const float lin = std::clamp(decode(half[i / 4 * 4 + c]) * inv, 0.0f, 1.0f);
          px[i + c] = uint8_t(std::pow(lin, 1.0f / 2.2f) * 255.0f + 0.5f);
        }
      for (size_t i = 3; i < px.size(); i += 4) px[i] = 255;
    } else {
      std::memcpy(px.data(), capture.mapped, px.size());
      bool bgra = swap_.format == VK_FORMAT_B8G8R8A8_UNORM || swap_.format == VK_FORMAT_B8G8R8A8_SRGB;
      for (size_t i = 0; i < px.size(); i += 4) {
        if (bgra) std::swap(px[i], px[i + 2]);
        px[i + 3] = 255;
      }
    }
    stbi_write_png(opts_.autoScreenshot.c_str(), int(swap_.extent.width), int(swap_.extent.height), 4, px.data(),
                   int(swap_.extent.width * 4));
    std::printf("[auto] captura de la ventana: %s (%u muestras)\n", opts_.autoScreenshot.c_str(), view_.accumulated);
    destroyBuffer(ctx_, capture);
  }

  if (export_.active && !slices_.active && export_.cancelled) {
    abortExport();  // sin guardar la toma a medias; el lote cierra conservando lo exportado
    if (shotBatch_.active) continueShotExportBatch();
    else stats_.message = "Render cancelado";
  } else if (export_.active && !slices_.active && export_.samplesDone >= export_.total) {
    finishExport();
    if (shotBatch_.active && !export_.active) {  // en dos fases, la fase 0 no cierra la toma
      ++shotBatch_.done;
      continueShotExportBatch();
    }
  }
}

}  // namespace mcrt
