#include "ui/SettingsPanel.h"

#include "convert/AnvilWorld.h"
#include "convert/Process.h"

#include <imgui.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>

#ifndef MCRT_VERSION
#define MCRT_VERSION "dev"
#endif

namespace mcrt {

namespace {
void help(const char* text) {
  ImGui::SameLine();
  ImGui::TextDisabled("(?)");
  if (ImGui::BeginItemTooltip()) {
    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 28.0f);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::EndTooltip();
  }
}

void statusLine(const char* name, bool compiled, bool available, bool active, const std::string& status) {
  ImVec4 col = active ? ImVec4(0.4f, 1.0f, 0.4f, 1.0f)
             : available ? ImVec4(0.9f, 0.9f, 0.5f, 1.0f)
                         : ImVec4(1.0f, 0.5f, 0.4f, 1.0f);
  ImGui::TextColored(col, "%s: %s", name, active ? "ACTIVO" : available ? "disponible" : compiled ? "no disponible" : "no compilado");
  ImGui::PushTextWrapPos(0.0f);
  ImGui::TextDisabled("%s", status.c_str());
  ImGui::PopTextWrapPos();
}
}  // namespace

void drawSettingsPanel(RenderSettings& s, Camera& cam, const UiStats& st, UiRequests& req, WorldDialog& world) {
  const ImGuiViewport* vp = ImGui::GetMainViewport();
  const float width = std::min(380.0f, vp->WorkSize.x * 0.45f);
  ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x - width, vp->WorkPos.y), ImGuiCond_Always);
  ImGui::SetNextWindowSize(ImVec2(width, vp->WorkSize.y), ImGuiCond_Always);
  ImGui::Begin("mcrt", nullptr, ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse);

  // --- Estado -----------------------------------------------------------------
  ImGui::Text("%s", st.gpu.c_str());
  if (st.hasScene) {
    ImGui::Text("Muestras: %u%s   %.1f ms/frame (trazado %.1f ms)", st.samples,
                (st.maxSamples && st.samples >= st.maxSamples) ? " (convergido)" : "", st.frameMs, st.traceMs);
    ImGui::Text("Render %ux%u -> salida %ux%u", st.renderW, st.renderH, st.outputW, st.outputH);
  } else {
    ImGui::TextWrapped("Arrastra un .schem (o .litematic/.nbt/.glb/.zip de mundo) a la ventana, o usa Abrir.");
  }
  if (ImGui::Button("Abrir... (Ctrl+O)")) req.openFile = true;
  ImGui::SameLine();
  if (ImGui::Button("Encuadrar (F)")) req.frameScene = true;
  ImGui::SameLine();
  if (ImGui::Button("Reiniciar")) req.resetAccumulation = true;
  if (st.converting) {
    ImGui::TextColored(ImVec4(1, 0.85f, 0.3f, 1), "%s", st.convertStage.c_str());
  }
  if (!st.message.empty()) {
    const bool isError = st.message.rfind("ERROR", 0) == 0;
    const bool isWarning = !isError && st.message.find("AVISO:") != std::string::npos;
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(isError     ? ImVec4(1.0f, 0.55f, 0.45f, 1.0f)
                       : isWarning ? ImVec4(1.0f, 0.85f, 0.3f, 1.0f)
                                   : ImVec4(0.7f, 0.85f, 1.0f, 1.0f),
                       "%s", st.message.c_str());
    ImGui::PopTextWrapPos();
    if (isError || isWarning) {
      if (ImGui::Button(isError ? "Copiar error" : "Copiar aviso")) {
        std::string text = st.message;
        if (!st.convertLog.empty()) text += "\n\n--- Log de conversión ---\n" + st.convertLog;
        ImGui::SetClipboardText(text.c_str());
      }
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("Copia el error y el log de conversión al portapapeles");
    }
  }
  ImGui::Separator();

  // --- Sol y cielo ----------------------------------------------------------------
  if (ImGui::CollapsingHeader("Sol y cielo", ImGuiTreeNodeFlags_DefaultOpen)) {
    ImGui::SliderFloat("Hora del día", &s.timeOfDay, 0.0f, 24.0f, "%.2f h");
    ImGui::SliderFloat("Azimut del sol", &s.sunAzimuth, 0.0f, 360.0f, "%.0f°");
    ImGui::SliderFloat("Intensidad sol", &s.sunIntensity, 0.0f, 12.0f);
    ImGui::ColorEdit3("Color sol", &s.sunColor.x, ImGuiColorEditFlags_Float);
    ImGui::Checkbox("Teñir según la hora", &s.sunColorByTime);
    help("Amanecer/atardecer anaranjados y noche oscura según la altura del sol.");
    ImGui::SliderFloat("Tamaño sol", &s.sunSize, 0.05f, 5.0f, "%.2f°");
    help("Diámetro angular: más grande = penumbras más suaves.");
    ImGui::Checkbox("Cielo", &s.skyEnabled);
    ImGui::SliderFloat("Intensidad cielo", &s.skyIntensity, 0.0f, 4.0f);
    ImGui::ColorEdit3("Cénit", &s.skyZenith.x, ImGuiColorEditFlags_Float);
    ImGui::ColorEdit3("Horizonte", &s.skyHorizon.x, ImGuiColorEditFlags_Float);

    ImGui::SeparatorText("HDRI");
    ImGui::Checkbox("Iluminar con HDRI", &s.useHdri);
    help("Mapa de entorno .hdr (equirectangular) como cielo y fuente de luz, muestreado por importancia.\n"
         "Solo ilumina: la cámara sigue viendo el cielo procedural (activa 'Ver HDRI de fondo' para verlo).");
    ImGui::BeginDisabled(!s.useHdri);
    std::string current = s.hdri.empty() ? (st.hdriNames.empty() ? std::string("(ninguno)") : st.hdriNames.front())
                                         : pathToUtf8(u8path(s.hdri).filename());
    if (ImGui::BeginCombo("Mapa", current.c_str())) {
      for (const auto& name : st.hdriNames)
        if (ImGui::Selectable(name.c_str(), name == current)) s.hdri = name;
      ImGui::EndCombo();
    }
    ImGui::SameLine();
    if (ImGui::Button("Cargar...")) req.openHdri = true;
    ImGui::SliderFloat("Rotación HDRI", &s.hdriRotation, -180.0f, 180.0f, "%.0f°");
    ImGui::SliderFloat("Intensidad HDRI", &s.hdriIntensity, 0.0f, 8.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
    ImGui::Checkbox("Ver HDRI de fondo", &s.hdriVisible);
    ImGui::Checkbox("Sumar sol procedural", &s.hdriKeepSun);
    ImGui::TextDisabled("HDRI incluidos: Poly Haven (polyhaven.com), CC0");
    ImGui::EndDisabled();
  }

  // --- Imagen (post) --------------------------------------------------------------
  if (ImGui::CollapsingHeader("Imagen (post-proceso)", ImGuiTreeNodeFlags_DefaultOpen)) {
    ImGui::SliderFloat("Exposición", &s.exposure, -6.0f, 6.0f, "%.2f EV");
    ImGui::SliderFloat("Contraste", &s.contrast, 0.5f, 1.8f);
    ImGui::SliderFloat("Saturación", &s.saturation, 0.0f, 2.0f);
    ImGui::SliderFloat("Vibrance", &s.vibrance, -1.0f, 1.5f);
    help("Satura más los colores apagados que los ya intensos (equivalente a RTX/Digital Vibrance).");
    ImGui::SliderFloat("Gamma", &s.gamma, 1.0f, 3.0f);
    const char* tms[] = {"Lineal (recorte)", "ACES", "Curva HDR ajustable", "Reinhard extendido"};
    int tm = int(s.tonemapper);
    if (ImGui::Combo("Tonemapper", &tm, tms, 4)) s.tonemapper = Tonemapper(tm);
    if (s.tonemapper == Tonemapper::HDRCurve || s.tonemapper == Tonemapper::Reinhard) {
      ImGui::SliderFloat("Peak / blanco", &s.hdrPeak, 1.5f, 64.0f, "%.1f", ImGuiSliderFlags_Logarithmic);
      help("Valor HDR que se mapea al blanco. Más alto = más detalle en luces fuertes.");
    }
    if (s.tonemapper == Tonemapper::HDRCurve) {
      ImGui::SliderFloat("Hombro", &s.hdrShoulder, 0.8f, 1.2f);
      ImGui::SliderFloat("Contraste curva", &s.hdrContrast, 1.0f, 2.0f);
      help("Curva de Lottes (GDC 2016): mapeo HDR->SDR configurable, comparable al panel RTX HDR.");
    }
  }

  // --- Niebla ----------------------------------------------------------------------
  if (ImGui::CollapsingHeader("Niebla")) {
    ImGui::Checkbox("Niebla volumétrica", &s.fogEnabled);
    ImGui::SliderFloat("Densidad", &s.fogDensity, 0.0005f, 0.1f, "%.4f", ImGuiSliderFlags_Logarithmic);
    ImGui::ColorEdit3("Color niebla", &s.fogColor.x, ImGuiColorEditFlags_Float);
    help("Medio homogéneo con dispersión: produce rayos de luz (god rays) en las sombras.");
  }

  // --- Trazado ---------------------------------------------------------------------
  if (ImGui::CollapsingHeader("Trazado", ImGuiTreeNodeFlags_DefaultOpen)) {
    ImGui::SliderInt("Rebotes de luz", &s.maxBounces, 1, 8);
    ImGui::SliderInt("Muestras por frame", &s.samplesPerFrame, 1, 16);
    ImGui::SliderInt("Límite de muestras", &s.maxSamples, 0, 16384, s.maxSamples ? "%d" : "sin límite");
    ImGui::SliderFloat("Resolución interna", &s.renderScale, 0.25f, 1.0f, "%.2fx");
    help("Escala de la resolución del path tracer respecto a la ventana. Con DLSS-RR es la resolución de entrada.");
    ImGui::Checkbox("Emisivos (glowstone, lava, linternas)", &s.emissivesEnabled);
    ImGui::SliderFloat("Fuerza emisiva", &s.emissiveScale, 0.0f, 8.0f);
    ImGui::Checkbox("Agua reflectiva / refractiva", &s.waterReflective);
    help("Activado: el agua es un dieléctrico (IOR 1.33) con Fresnel, refracción y absorción.\n"
         "Desactivado: lámina semitransparente teñida.");
  }

  // --- Iluminación avanzada (NVIDIA RTX GI / ReSTIR) ------------------------------
  if (ImGui::CollapsingHeader("Iluminación avanzada", ImGuiTreeNodeFlags_DefaultOpen)) {
    ImGui::BeginDisabled(!st.sharcAvailable);
    ImGui::Checkbox("Caché de radiancia (SHaRC)", &s.sharc);
    ImGui::EndDisabled();
    help("SHaRC (NVIDIA RTX Global Illumination): guarda la luz que sale de cada zona de la escena en una\n"
         "rejilla de vóxeles y la reutiliza en los rebotes indirectos. Interiores y cuevas mucho más\n"
         "claros y con menos ruido (rebotes casi infinitos). Es una aproximación: puede suavizar algo\n"
         "la luz indirecta en esquinas.");
    if (!st.sharcAvailable) ImGui::TextDisabled("SHaRC: %s", st.sharcStatus.c_str());
    ImGui::BeginDisabled(!st.sharcAvailable || !s.sharc);
    ImGui::SliderFloat("Detalle de la caché", &s.sharcSceneScale, 10.0f, 200.0f, "%.0f", ImGuiSliderFlags_Logarithmic);
    help("Más alto = vóxeles más pequeños (más detalle, más ruido y memoria).");
    ImGui::SliderInt("Frames de la caché", &s.sharcAccumFrames, 4, 256, "%d", ImGuiSliderFlags_Logarithmic);
    help("Cuántos frames promedia cada vóxel. Más = más estable; menos = reacciona antes a cambios.");
    ImGui::EndDisabled();
    ImGui::Checkbox("ReSTIR (luces emisivas)", &s.restir);
    help("ReSTIR DI: cada píxel elige la mejor de varias luces candidatas y reutiliza las elecciones de\n"
         "sus vecinos y del frame anterior. Muchas antorchas, linternas o lava con mucho menos ruido.");
    ImGui::BeginDisabled(!s.restir);
    ImGui::SliderInt("Candidatos", &s.restirCandidates, 1, 64);
    ImGui::SliderInt("Vecinos (espacial)", &s.restirSpatial, 0, 16);
    ImGui::Checkbox("Reuso temporal", &s.restirTemporal);
    ImGui::EndDisabled();
  }

  // --- Denoisers -------------------------------------------------------------------
  if (ImGui::CollapsingHeader("Denoisers", ImGuiTreeNodeFlags_DefaultOpen)) {
    ImGui::BeginDisabled(!st.dlssAvailable);
    ImGui::Checkbox("DLSS Ray Reconstruction", &s.dlssRR);
    {
      static const int ids[] = {6, 5, 4, 0};
      static const char* names[] = {"DLSS 4.5 (preset F, transformer 2ª gen.)", "DLSS 4 (preset E)", "DLSS 4 (preset D)",
                                    "El que elija el driver"};
      int cur = 0;
      for (int i = 0; i < 4; ++i)
        if (ids[i] == s.dlssPreset) cur = i;
      if (ImGui::Combo("Modelo RR", &cur, names, 4)) s.dlssPreset = ids[cur];
      help("DLSS 4.5 Ray Reconstruction usa el transformer de segunda generación: más detalle y estabilidad.\n"
           "Necesita un driver NVIDIA 580 o superior. Cambiar el modelo recrea DLSS-RR.");
    }
    ImGui::EndDisabled();
    statusLine("DLSS-RR", st.dlssCompiled, st.dlssAvailable, st.dlssActive, st.dlssStatus);
    ImGui::BeginDisabled(!st.optixAvailable);
    ImGui::Checkbox("Denoiser OptiX", &s.optixDenoiser);
    ImGui::SliderInt("Denoise cada N muestras", &s.optixEveryNFrames, 1, 64);
    ImGui::EndDisabled();
    statusLine("OptiX", st.optixCompiled, st.optixAvailable, st.optixActive, st.optixStatus);
    if (st.optixActive) ImGui::Text("OptiX: %.1f ms", st.optixMs);
  }

  // --- Cámara ----------------------------------------------------------------------
  if (ImGui::CollapsingHeader("Cámara")) {
    ImGui::SliderFloat("FOV", &s.fov, 10.0f, 120.0f, "%.0f°");
    ImGui::SliderFloat("Apertura (DOF)", &s.aperture, 0.0f, 1.0f, "%.3f");
    ImGui::SliderFloat("Distancia de enfoque", &s.focusDistance, 0.5f, 500.0f, "%.1f", ImGuiSliderFlags_Logarithmic);
    help("Haz click (sin arrastrar) sobre la imagen para enfocar ese punto.");
    ImGui::SliderFloat("Velocidad WASD", &s.moveSpeed, 0.1f, 10.0f, "%.1f", ImGuiSliderFlags_Logarithmic);
    ImGui::DragFloat3("Pivote", &cam.target.x, 0.1f);
    ImGui::DragFloat("Distancia", &cam.distance, 0.1f, 0.5f, 4000.0f);
    ImGui::TextDisabled("Izq: orbitar/enfocar  Der/Medio: desplazar\nRueda: zoom  WASD/QE: mover  Shift: rápido\nTab: ocultar panel  P: captura  F: encuadrar");
  }

  // --- Exportar / presets --------------------------------------------------------------
  if (ImGui::CollapsingHeader("Exportar y presets", ImGuiTreeNodeFlags_DefaultOpen)) {
    const char* res[] = {"1280x720", "1920x1080", "2560x1440", "3840x2160 (4K)", "Ventana"};
    static int resIdx = 1;
    if (ImGui::Combo("Resolución PNG", &resIdx, res, 5)) {
      const int w[] = {1280, 1920, 2560, 3840, 0}, h[] = {720, 1080, 1440, 2160, 0};
      s.exportWidth = w[resIdx];
      s.exportHeight = h[resIdx];
    }
    ImGui::InputInt("Ancho", &s.exportWidth);
    ImGui::InputInt("Alto", &s.exportHeight);
    s.exportWidth = std::clamp(s.exportWidth, 0, 3840);
    s.exportHeight = std::clamp(s.exportHeight, 0, 2160);
    ImGui::SliderInt("Muestras PNG", &s.exportSamples, 16, 8192, "%d", ImGuiSliderFlags_Logarithmic);
    ImGui::BeginDisabled(!st.hasScene || st.exporting);
    if (ImGui::Button("Exportar PNG...")) req.exportPng = true;
    ImGui::SameLine();
    if (ImGui::Button("Captura rápida (P)")) req.quickScreenshot = true;
    ImGui::EndDisabled();
    if (st.exporting) ImGui::ProgressBar(st.exportProgress, ImVec2(-1, 0), "Exportando...");
    if (ImGui::Button("Guardar preset...")) req.savePreset = true;
    ImGui::SameLine();
    if (ImGui::Button("Cargar preset...")) req.loadPreset = true;
  }

  if (ImGui::CollapsingHeader("Escena y conversión")) {
    if (st.hasScene) {
      ImGui::TextWrapped("%s", st.scenePath.c_str());
      ImGui::Text("%zu bloques, %zu triángulos", st.blocks, st.triangles);
      ImGui::Text("%zu bloques emisivos, %zu triángulos de luz", st.emissiveBlocks, st.emissiveTris);
    }
    ImGui::TextDisabled("Log de conversión:");
    ImGui::SameLine();
    if (ImGui::SmallButton("Copiar log")) ImGui::SetClipboardText(st.convertLog.c_str());
    ImGui::BeginChild("convlog", ImVec2(0, 160), ImGuiChildFlags_Borders);
    ImGui::TextUnformatted(st.convertLog.c_str());
    if (st.converting) ImGui::SetScrollHereY(1.0f);
    ImGui::EndChild();
    ImGui::Checkbox("mcschemora --offline", &s.offlineConversion);
  }
  // --- Acerca de (atribuciones exigidas por las licencias) ---------------------------------
  if (ImGui::CollapsingHeader("Acerca de")) {
    ImGui::Text("mcrt %s", MCRT_VERSION);
    ImGui::TextDisabled("https://github.com/EpicSpartanRyan/mcrt");
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted("Código de mcrt bajo licencia MIT. Los componentes de terceros conservan sus "
                           "propias licencias: ver THIRD_PARTY_NOTICES.md y la carpeta licenses/ junto al programa.");
    ImGui::Separator();
    if (st.dlssCompiled)
      ImGui::TextUnformatted("Este programa usa NVIDIA DLSS (DLSS SDK, Ray Reconstruction).");
    if (st.optixCompiled)
      ImGui::TextUnformatted("Este programa usa NVIDIA OptiX para el denoiser.");
    if (st.dlssCompiled || st.optixCompiled)
      ImGui::TextDisabled("NVIDIA, DLSS, OptiX y RTX son marcas de NVIDIA Corporation.");
    ImGui::TextUnformatted("Conversión de schematics: mcschemora (MIT), con datos de terceros bajo sus propios términos.");
    ImGui::Separator();
    ImGui::TextUnformatted("NOT AN OFFICIAL MINECRAFT PRODUCT. NOT APPROVED BY OR ASSOCIATED WITH MOJANG OR MICROSOFT.");
    ImGui::TextDisabled("Las texturas de Minecraft no se incluyen: se descargan al convertir y se guardan en caché local.");
    ImGui::PopTextWrapPos();
  }
  ImGui::End();

  // --- Diálogo de mundo (fase 2) -----------------------------------------------------
  if (world.open) {
    ImGui::OpenPopup("Mundo Java (.zip)");
    world.open = false;
  }
  ImGui::SetNextWindowSize(ImVec2(460, 0), ImGuiCond_Appearing);
  if (ImGui::BeginPopupModal("Mundo Java (.zip)", nullptr)) {
    ImGui::TextWrapped("%s", pathToUtf8(u8path(world.zipPath).filename()).c_str());
    if (world.info.ok) {
      ImGui::Text("Nivel: %s  (versión %s)", world.info.name.c_str(), world.info.version.c_str());
      ImGui::Text("Spawn: %d %d %d   regiones: %d", world.info.spawnX, world.info.spawnY, world.info.spawnZ,
                  world.info.regionCount);
      ImGui::Text("Regiones X [%d..%d]  Z [%d..%d]", world.info.minRegionX, world.info.maxRegionX,
                  world.info.minRegionZ, world.info.maxRegionZ);
    } else {
      ImGui::TextColored(ImVec4(1, 0.5f, 0.4f, 1), "%s", world.info.error.c_str());
    }
    ImGui::InputInt("Centro X", &world.selection.centerX);
    ImGui::InputInt("Centro Z", &world.selection.centerZ);
    ImGui::SliderInt("Radio (bloques)", &world.selection.radius, 8, 4096, "%d", ImGuiSliderFlags_Logarithmic);
    ImGui::InputInt("Radio exacto", &world.selection.radius, 16, 256);
    world.selection.radius = std::clamp(world.selection.radius, 1, 1000000);
    help("Sin límite de tamaño: las zonas grandes se parten en baldosas que se convierten en paralelo\n"
         "(mcschemora acepta como máximo ~16.7 millones de celdas por archivo). El límite real es la RAM\n"
         "y la VRAM: cientos de miles de bloques van bien; decenas de millones tardan y ocupan mucho.");
    ImGui::DragIntRange2("Altura Y", &world.selection.minY, &world.selection.maxY, 1.0f, -64, 320);
    const char* dims[] = {"overworld", "nether", "end"};
    int d = world.selection.dimension == "nether" ? 1 : world.selection.dimension == "end" ? 2 : 0;
    if (ImGui::Combo("Dimensión", &d, dims, 3)) world.selection.dimension = dims[d];
    if (ImGui::Button("Usar spawn")) {
      world.selection.centerX = world.info.spawnX;
      world.selection.centerZ = world.info.spawnZ;
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(!world.info.ok || world.info.regionCount == 0);
    if (ImGui::Button("Todo el mundo")) {  // caja que cubre todas las regiones (.mca) del mundo
      int x0 = world.info.minRegionX * 512, x1 = world.info.maxRegionX * 512 + 511;
      int z0 = world.info.minRegionZ * 512, z1 = world.info.maxRegionZ * 512 + 511;
      world.selection.centerX = (x0 + x1) / 2;
      world.selection.centerZ = (z0 + z1) / 2;
      world.selection.radius = (std::max(x1 - x0, z1 - z0) + 1) / 2;
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Toda la altura")) {
      world.selection.minY = -64;
      world.selection.maxY = 320;
    }
    long long side = 2LL * world.selection.radius + 1;
    int height = std::abs(world.selection.maxY - world.selection.minY) + 1;
    int tileSide = worldTileSide(height);
    long long tiles = ((side + tileSide - 1) / tileSide) * ((side + tileSide - 1) / tileSide);
    ImGui::Text("Zona: %lldx%lld bloques, %d de alto (%lld baldosa%s de %d)", side, side, height, tiles,
                tiles == 1 ? "" : "s", tileSide);
    if (side * side * height > 400LL * 1000 * 1000)
      ImGui::TextColored(ImVec4(1, 0.75f, 0.3f, 1), "Zona enorme: puede tardar mucho y necesitar mucha RAM/VRAM.");
    ImGui::Separator();
    if (ImGui::Button("Renderizar zona")) {
      world.confirmed = true;
      ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancelar")) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
  }
}

}  // namespace mcrt
