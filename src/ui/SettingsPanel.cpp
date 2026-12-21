#include "ui/SettingsPanel.h"

#include "convert/Process.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>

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

// Nerd statistics: un solo formateador para la sección y para el portapapeles (pedido de Bryan:
// pasarle el informe a un equipo técnico, p. ej. para render en la nube). Exacto vs estimado
// va etiquetado línea a línea; la GPU no expone contadores por tipo de núcleo, así que el
// cómputo acumulado de CUDA/RT/tensor es un modelo con las constantes a la vista para auditar.
// PARA CLAUDE: nombres de categoría duplicados de allocCategoryName (Resources.cpp) para no
// arrastrar Vulkan al panel; mantener en sincronía. Correcciones 2026-12-20 tras la primera
// salida real de Bryan: escena/BVH en escenas pequeñas son KiB (se mostraban 0.0 MiB y leían
// como error), el total de exportación no cuadraba con la suma de partes (ahora hay línea de
// resto explícita) y Post+guardado va desglosado por fases. Modelo de cómputo acumulado:
//  - CUDA: anclado al tiempo GPU ocupado de trazado x pico FP32 de la GPU detectada x
//    utilización asumida 25% central (rango 10-40%): un path tracer es memory-bound y el
//    modelo anterior (2000 FLOP/rayo) ignoraba el shading y la marcha analítica del océano, quedaba
//    15-75x corto contra el techo de la 3060 en 91 s. Se muestra el FLOP/rayo equivalente
//    derivado. Pico por nombre de dispositivo (tabla pequeña; desconocida = 10 TFLOPS
//    conservador). Acumulado en TFLOP (legible), velocidad promedio en TFLOPS aparte.
//  - RT: rayos totales x 512 pasos de marcha/nodos x 10 ops = 5120 ops/rayo
//    (TFLOP-equivalente de travesía; los núcleos RT no hacen FLOPs, hacen intersecciones).
//  - Tensor: denoiser OptiX 1 pasada x píxeles x 25000 MAC/píxel x 2 FLOP/MAC. DLSS no corre
//    en la exportación (solo en la vista previa), así que no entra; si algún día entra, sumar
//    sus frames aquí. Todo es orden de magnitud, no medición.
std::string nerdStatsText(const UiStats& st) {
  static const char* kCats[8] = {"Escena (geometría/vóxeles)", "BVH (BLAS/TLAS)", "Texturas", "Acumulación",
                                 "Pases/G-buffers", "Denoiser (DLSS/OptiX)", "HDRI", "Otros"};
  auto mb = [](uint64_t b) { return double(b) / double(1 << 20); };
  // Valores < 1 MiB en KiB: "0.0 MiB" en escena/BVH de una casa pequeña leía como error.
  auto sizeText = [&mb](uint64_t b) {
    char tmp[64];
    if (b < (1u << 20)) std::snprintf(tmp, sizeof(tmp), "%.0f KiB", double(b) / 1024.0);
    else std::snprintf(tmp, sizeof(tmp), "%.1f MiB", mb(b));
    return std::string(tmp);
  };
  char buf[768];
  std::string out = "mcrt nerd statistics\nGPU: " + st.gpu + "\n";
  out += "VRAM en vivo (exacto, contabilizado al asignar):\n";
  for (int i = 0; i < 8; ++i) {
    if (!st.nerd.vramBytes[i]) continue;
    out += "  " + std::string(kCats[i]) + ": " + sizeText(st.nerd.vramBytes[i]) + "\n";
  }
  std::snprintf(buf, sizeof(buf), "  Total contabilizado: %.1f MiB\n", mb(st.nerd.vramTotal));
  out += buf;
  if (st.nerd.processVram) {
    const uint64_t gap = st.nerd.processVram > st.nerd.vramTotal ? st.nerd.processVram - st.nerd.vramTotal : 0;
    std::snprintf(buf, sizeof(buf),
                  "  Uso del proceso según el driver: %.1f MiB (diferencia %.1f MiB: memoria interna de "
                  "DLSS/OptiX + heap de Vulkan reservado sin usar, no contabilizada arriba)\n",
                  mb(st.nerd.processVram), mb(gap));
    out += buf;
  }
  const UiStats::Nerd& n = st.nerd;
  if (!n.hasExport) {
    out += "Último render exportado: ninguno todavía\n";
    return out;
  }
  const uint64_t pixels = uint64_t(n.expW) * n.expH;
  const uint64_t primaryRays = pixels * n.expSpp;
  const double raysPerSample = 1.0 + n.expBounces * 0.7;
  const double estRays = double(primaryRays) * raysPerSample;
  // Cómputo acumulado estimado de todo el render, por tipo de núcleo (constantes del modelo
  // en el comentario de arriba y repetidas en cada línea para que el informe se audite solo).
  const double traceS = n.traceGpuMs / 1000.0;
  // Pico FP32 (TFLOPS) por nombre de GPU; tabla de RTX comunes, conservador si no se conoce.
  auto peakFp32 = [](const std::string& g) {
    struct E { const char* name; double tflops; };
    static const E kTable[] = {{"5090", 104.8}, {"5080", 56.3}, {"5070 Ti", 43.9}, {"5070", 30.9},
                               {"4090", 82.6}, {"4080", 48.7}, {"4070 Ti", 40.1}, {"4070", 29.2},
                               {"4060 Ti", 22.1}, {"4060", 15.1}, {"3090", 35.6}, {"3080", 29.8},
                               {"3070", 20.3}, {"3060 Ti", 16.2}, {"3060", 12.7}, {"2080 Ti", 13.4},
                               {"2080", 10.1}, {"2070", 7.5}, {"2060", 6.5}};
    for (const E& e : kTable) if (g.find(e.name) != std::string::npos) return e.tflops;
    return 10.0;
  };
  const double peak = peakFp32(st.gpu);
  const double util = 0.25;  // central; rango honesto 10-40% en un path tracer memory-bound
  const double cudaTflop = traceS * peak * util;              // acumulado, TFLOP
  const double cudaTflopLo = traceS * peak * 0.10;
  const double cudaTflopHi = traceS * peak * 0.40;
  const double rtTflopEq = estRays * 512.0 * 10.0 / 1e12;    // acumulado, TFLOP-equivalente
  const double tensorTflop = n.optixUsed ? double(pixels) * 25000.0 * 2.0 / 1e12 : 0.0;
  std::snprintf(buf, sizeof(buf), "Último render exportado: %ux%u, %u spp, %d rebotes máx\n", n.expW, n.expH,
                n.expSpp, n.expBounces);
  out += buf;
  std::snprintf(buf, sizeof(buf), "  Píxeles: %llu (exacto)\n  Rayos primarios: %llu (exacto)\n",
                (unsigned long long)pixels, (unsigned long long)primaryRays);
  out += buf;
  std::snprintf(buf, sizeof(buf), "  Rayos totales: ~%.3g (estimado, modelo 1 + rebotes*0.7 por muestra)\n", estRays);
  out += buf;
  std::snprintf(buf, sizeof(buf),
                "  Trazado GPU: %.1f ms (exacto, timestamps Vulkan)\n  Pases previos GPU (SHaRC/ReSTIR): %.1f ms (exacto)\n",
                n.traceGpuMs, n.preGpuMs);
  out += buf;
  if (n.optixWallMs > 0) {
    std::snprintf(buf, sizeof(buf), "  OptiX denoiser: %.1f ms (reloj de pared; tensor es caja cerrada, solo tiempo)\n",
                  n.optixWallMs);
    out += buf;
  }
  std::snprintf(buf, sizeof(buf),
                "  Post + guardado: %.1f ms (reloj de pared) = post GPU %.1f + lectura a CPU %.1f + "
                "cuantización/dither %.1f + PNG/JPG %.1f + PSD/EXR %.1f ms\n",
                n.postWallMs, n.postGpuWallMs, n.readbackWallMs, n.quantizeWallMs, n.pngJpgWallMs, n.psdExrWallMs);
  out += buf;
  {  // El total incluye esperas del bucle de presentación entre franjas: resto explícito.
    const double accounted = n.traceGpuMs + n.preGpuMs + n.optixWallMs + n.postWallMs;
    const double rest = std::max(0.0, n.totalWallMs - accounted);
    std::snprintf(buf, sizeof(buf),
                  "  Total exportación: %.1f s (reloj de pared; resto sin contabilizar %.1f s: esperas, "
                  "presentación y bucle entre franjas)\n",
                  n.totalWallMs / 1000.0, rest / 1000.0);
    out += buf;
  }
  out += "  Cómputo acumulado de todo el render (estimado, modelo auditable):\n";
  std::snprintf(buf, sizeof(buf),
                "    CUDA: ~%.0f TFLOP acumulados (rango %.0f-%.0f; trazado %.1f s x pico FP32 %.1f TFLOPS x "
                "utilización asumida 25%%, rango 10-40%%; equivale a ~%.0f FLOP/rayo), ~%.2f TFLOPS de "
                "promedio en el trazado\n",
                cudaTflop, cudaTflopLo, cudaTflopHi, traceS, peak,
                estRays > 0 ? cudaTflop * 1e12 / estRays : 0.0, peak * util);
  out += buf;
  std::snprintf(buf, sizeof(buf),
                "    RT: ~%.1f TFLOP-equivalente acumulados (rayos x 512 pasos de marcha/nodos x 10 ops), "
                "~%.3f TFLOPS-eq de promedio, ~%.3g intersecciones/s\n",
                rtTflopEq, traceS > 0 ? rtTflopEq / traceS : 0.0, traceS > 0 ? estRays / traceS : 0.0);
  out += buf;
  // PARA CLAUDE (2026-12-20): Bryan pidió usar los núcleos RT "de verdad". Auditoría: ya se
  // usan en el 100% de los rayos de escena (primarios, rebotes, sombras, sondas) vía
  // rayQueryEXT contra BLAS/TLAS de triángulos (geometría opaca marcada OPAQUE, fast-trace +
  // compactación). Lo único que no pasa por RT es la superficie analítica del océano, las
  // nubes y el shading, que no son geometría de triángulos. Esta línea lo deja en el informe.
  out += "    Núcleos RT: 100% de los rayos de escena por ray query hardware (BLAS/TLAS); "
         "fuera de RT solo océano analítico, nubes y shading\n";
  if (n.optixUsed) {
    std::snprintf(buf, sizeof(buf),
                  "    Tensor: ~%.3f TFLOP acumulados (OptiX 1 pasada x píxeles x 25000 MAC/píxel x 2), "
                  "~%.2f TFLOPS de promedio durante el denoiser\n",
                  tensorTflop, n.optixWallMs > 0 ? tensorTflop / (n.optixWallMs / 1000.0) : 0.0);
    out += buf;
  } else {
    out += "    Tensor: sin uso en esta exportación (sin denoiser OptiX; DLSS no corre al exportar)\n";
  }
  if (traceS > 0) {
    std::snprintf(buf, sizeof(buf), "  Ritmo: ~%.3g rayos/s primarios (exacto)\n", double(primaryRays) / traceS);
    out += buf;
  }
  out += "  VRAM en el pico de la exportación (exacto):\n";
  for (int i = 0; i < 8; ++i) {
    if (!n.expVramBytes[i]) continue;
    out += "    " + std::string(kCats[i]) + ": " + sizeText(n.expVramBytes[i]) + "\n";
  }
  std::snprintf(buf, sizeof(buf), "    Total: %.1f MiB\n", mb(n.expVramTotal));
  out += buf;
  return out;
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

void drawSettingsPanel(RenderSettings& s, Camera& cam, const UiStats& st, UiRequests& req) {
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
    ImGui::TextDisabled("Interfaz: %.0f fps (va aparte del render)", st.uiMs > 0.0f ? 1000.0f / st.uiMs : 0.0f);
    ImGui::Text("Render %ux%u -> salida %ux%u", st.renderW, st.renderH, st.outputW, st.outputH);
    // Preview vs PNG: fuente actual y swapchain SDR (si no fuera SDR, la preview no
    // coincidiria con el PNG ni responderia al brillo SDR de Windows: se marca en rojo).
    if (!st.previewSource.empty() || !st.swapchainInfo.empty()) {
      const bool hdr = st.swapchainInfo.find("HDR") != std::string::npos;
      ImGui::TextColored(hdr ? ImVec4(1.0f, 0.55f, 0.45f, 1.0f) : ImVec4(0.62f, 0.62f, 0.62f, 1.0f),
                         "Preview: %s - %s", st.previewSource.c_str(), st.swapchainInfo.c_str());
    }
  } else {
    ImGui::TextWrapped("Arrastra un .schem (o .litematic/.nbt/.glb/.zip de mundo) a la ventana, o usa Abrir.");
  }
  if (ImGui::Button("Abrir... (Ctrl+O)")) req.openFile = true;
  ImGui::SameLine();
  if (ImGui::Button("Encuadrar")) req.frameScene = true;
  ImGui::SameLine();
  if (ImGui::Button("Reiniciar")) req.resetAccumulation = true;
  if (st.converting) {
    ImGui::TextColored(ImVec4(1, 0.85f, 0.3f, 1), "%s", st.convertStage.c_str());
  }
  // Barra de estado del render (pedido de Bryan): si está renderizando y qué toma, o en reposo.
  // PARA CLAUDE: el texto lo arma App (renderStatus); aquí solo se pinta y se pide cancelar.
  if (st.exporting) {
    ImGui::TextColored(ImVec4(0.55f, 0.95f, 0.55f, 1), "%s", st.renderStatus.c_str());
    ImGui::SameLine();
    // PARA CLAUDE (2026-12-21, Bryan): dos botones "Cancelar render" visibles a la vez
    // (barra de estado y seccion Exportar) = mismo ID de ImGui; sufijos ### unicos.
    if (ImGui::SmallButton("Cancelar render###cancelarBarraEstado")) req.cancelExport = true;
    ImGui::ProgressBar(st.exportProgress, ImVec2(-1, 0), st.exportLabel.empty() ? "Renderizando..." : st.exportLabel.c_str());
  } else {
    ImGui::TextDisabled("%s", st.renderStatus.empty() ? "Sin render en curso" : st.renderStatus.c_str());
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
    if (isError || isWarning || st.message.find("Fallaron:") != std::string::npos) {
      if (ImGui::Button(isError ? "Copiar error" : "Copiar aviso")) {
        std::string text = st.message;
        if (!st.convertLog.empty()) text += "\n\n--- Log de conversión ---\n" + st.convertLog;
        ImGui::SetClipboardText(text.c_str());
      }
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("Copia el error y el log de conversión al portapapeles");
    }
  }
  if (!st.vramNote.empty()) {
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.3f, 1.0f), "%s", st.vramNote.c_str());
    ImGui::PopTextWrapPos();
  }
  ImGui::Separator();

  // --- Texture pack ---------------------------------------------------------------
  if (ImGui::CollapsingHeader("Texture pack", ImGuiTreeNodeFlags_DefaultOpen)) {
    std::string current = "Vanilla";
    if (!s.texturePack.empty()) {
      current = pathToUtf8(u8path(s.texturePack).filename());
      for (const auto& p : st.packs)
        if (p.path == s.texturePack) current = p.name;
    }
    if (ImGui::BeginCombo("Pack", current.c_str())) {
      if (ImGui::Selectable("Vanilla", s.texturePack.empty())) s.texturePack.clear();
      for (const auto& p : st.packs)
        if (ImGui::Selectable(p.name.c_str(), p.path == s.texturePack)) s.texturePack = p.path;
      ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered() && !s.texturePack.empty()) ImGui::SetTooltip("%s", s.texturePack.c_str());
    ImGui::SameLine();
    if (ImGui::Button("Cargar...##pack")) req.openTexturePack = true;
    ImGui::SameLine();
    if (ImGui::SmallButton("Buscar")) req.refreshTexturePacks = true;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Vuelve a buscar packs en texture-packs/ y en resourcepacks de Minecraft");
    help("Texture pack de Minecraft (.zip o carpeta). Si trae mapas LabPBR (_n y _s), las superficies\n"
         "tienen relieve (normal map), reflejos con su rugosidad, metales y zonas que brillan.\n"
         "Se buscan en la carpeta texture-packs/ (junto a mcrt o en la carpeta de trabajo) y en\n"
         "%APPDATA%/.minecraft/resourcepacks. Cambiar de pack recarga la escena (sin convertirla otra vez).\n"
         "No se aplican CTM (texturas conectadas de OptiFine) ni modelos de bloque del pack.");
    const int resOpts[] = {16, 32, 64, 128, 256};
    char resLabel[32];
    std::snprintf(resLabel, sizeof(resLabel), "%d px por bloque", s.packMaxRes);
    ImGui::BeginDisabled(s.texturePack.empty());
    if (ImGui::BeginCombo("Resolución máx.", resLabel)) {
      for (int r : resOpts) {
        char l[32];
        std::snprintf(l, sizeof(l), "%d px por bloque", r);
        if (ImGui::Selectable(l, r == s.packMaxRes)) s.packMaxRes = r;
      }
      ImGui::EndCombo();
    }
    help("Las texturas del pack más grandes se reducen a este tamaño (menos VRAM). 16 = como vanilla.");
    ImGui::SliderFloat("Relieve (normal map)", &s.pbrNormalStrength, 0.0f, 2.0f, "%.2f");
    ImGui::SliderFloat("Oclusión (AO)", &s.pbrAo, 0.0f, 1.0f, "%.2f");
    help("Oscurece las grietas y juntas según el canal azul del mapa _n.");
    ImGui::Checkbox("Reflejos y metales (_s)", &s.pbrSpecular);
    help("Rugosidad, reflectancia (F0) y metales del mapa _s. Apagado: todo difuso, como vanilla.");
    ImGui::SliderFloat("Emisión del pack", &s.pbrEmission, 0.0f, 4.0f, "%.2f");
    help("Brillo de los texels que el pack marca como emisivos (canal alfa de _s): menas, lava, linternas...");
    ImGui::EndDisabled();
    if (st.packPending) {
      ImGui::TextColored(ImVec4(0.6f, 0.8f, 1.0f, 1.0f), st.converting ? "Aplicando el pack..." : "Pendiente de recargar la escena");
    } else if (!st.packStatus.empty()) {
      const bool err = st.packStatus.rfind("ERROR", 0) == 0;
      ImGui::PushTextWrapPos(0.0f);
      if (err) ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.35f, 1.0f), "%s", st.packStatus.c_str());
      else ImGui::TextDisabled("%s", st.packStatus.c_str());
      ImGui::PopTextWrapPos();
    }
  }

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
    const char* tms[kTonemapperCount] = {"Lineal (recorte)", "ACES 1.0 (fitted)", "Curva HDR ajustable",
                                         "Reinhard extendido", "AgX Punchy", "ACES 2.0 (aprox.)"};
    int tm = int(s.tonemapper);
    if (ImGui::Combo("Tonemapper", &tm, tms, kTonemapperCount)) s.tonemapper = Tonemapper(tm);
    if (s.tonemapper == Tonemapper::AgXPunchy)
      help("AgX de Troy Sobotka (ajuste polinómico) con el look Punchy de Blender: las luces fuertes van a\n"
           "blanco de forma natural, pero los rojos muy saturados giran hacia naranja (la lava de demo_house,\n"
           "+21° de tono y -32% de saturación). Para lava roja, ACES 2.0 o la curva HDR.");
    if (s.tonemapper == Tonemapper::ACES2)
      help("Aproximación en shader de ACES 2.0: su curva de tono exacta (SDR 100 nits) con el color en Oklab y\n"
           "el tono fijo, en vez de su espacio JMh y sus tablas de gamut. No es la transformada de referencia.");
    if (s.tonemapper == Tonemapper::HDRCurve || s.tonemapper == Tonemapper::Reinhard) {
      ImGui::SliderFloat("Peak / blanco", &s.hdrPeak, 1.5f, 64.0f, "%.1f", ImGuiSliderFlags_Logarithmic);
      help("Valor HDR que se mapea al blanco. Más alto = más detalle en luces fuertes.");
    }
    if (s.tonemapper == Tonemapper::HDRCurve) {
      ImGui::SliderFloat("Hombro", &s.hdrShoulder, 0.8f, 1.2f);
      ImGui::SliderFloat("Contraste curva", &s.hdrContrast, 1.0f, 2.0f);
      help("Curva de Lottes (GDC 2016): mapeo HDR->SDR configurable, comparable al panel RTX HDR.");
    }
    ImGui::SliderFloat("Calidez", &s.warmth, 0.0f, 1.5f, s.warmth > 0.0f ? "%.2f" : "neutro");
    help("Tono de atardecer: sombras hacia rosa-morado y luces hacia naranja, sin cambiar el brillo.\n"
         "1 = el color de la luz de las 17:30 aunque sea otra hora o haya HDRI. No cambia la iluminación\n"
         "ni reinicia la acumulación.");
    ImGui::Checkbox("Bloom", &s.bloom);
    ImGui::BeginDisabled(!s.bloom);
    ImGui::SliderFloat("Fuerza del bloom", &s.bloomIntensity, 0.0f, 6.0f, "%.2f");
    ImGui::SliderFloat("Umbral del bloom", &s.bloomThreshold, 0.02f, 4.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
    ImGui::SliderFloat("Radio del bloom", &s.bloomRadius, 0.0f, 1.0f, "%.2f");
    ImGui::SliderFloat("Contraste local", &s.bloomLocalContrast, 0.0f, 4.0f, s.bloomLocalContrast > 0.0f ? "%.2f" : "no (umbral absoluto)");
    ImGui::EndDisabled();
    help("Bloom dual-Kawase en HDR, antes del tonemapping: lo que pasa del umbral (caras al sol, cielo,\n"
         "emisivos) suelta un halo que se suma a la imagen. Umbral: brillo ya expuesto a partir del que\n"
         "algo brilla (más bajo = brilla más superficie). Radio: de halo pegado al objeto a halo muy ancho.\n"
         "Contraste local: además hay que superar k veces el brillo medio del entorno, así brillan los cantos\n"
         "y bordes donde pega el sol y no las zonas claras uniformes (cielo, agua, césped). No reinicia la acumulación.");
  }

  // --- Nubes ----------------------------------------------------------------------
  if (ImGui::CollapsingHeader("Nubes")) {
    ImGui::Checkbox("Nubes estilizadas", &s.clouds);
    ImGui::BeginDisabled(!s.clouds);
    ImGui::SliderFloat("Altura de las nubes", &s.cloudHeight, -64.0f, 320.0f, "Y %.0f");
    ImGui::SliderFloat("Grosor", &s.cloudThickness, 1.0f, 24.0f, "%.1f bloques");
    ImGui::SliderFloat("Tamaño de celda", &s.cloudCellSize, 4.0f, 48.0f, "%.0f bloques");
    ImGui::SliderFloat("Cobertura", &s.cloudCoverage, 0.0f, 1.0f, "%.2f");
    ImGui::SliderFloat("Redondez", &s.cloudRoundness, 0.0f, 1.0f, "%.2f");
    ImGui::SliderFloat("Sombra de las nubes", &s.cloudShadows, 0.0f, 1.0f, "%.2f");
    ImGui::EndDisabled();
    help("Nubes como las de Rethinking Voxels: celdas cuadradas como las de Minecraft (generadas con ruido,\n"
         "no la textura del juego) con las aristas redondeadas, blancas arriba, azuladas abajo y con borde\n"
         "brillante a contraluz. Se ven en el cielo y reflejadas en el agua, y dan sombra al terreno con\n"
         "el sol procedural. Si cortan la escena, su altura se sube al cargarla.");
  }

  // --- Mundo esférico ----------------------------------------------------------------
  if (ImGui::CollapsingHeader("Mundo esférico")) {
    ImGui::Checkbox("Mundo esférico (petit planet)", &s.curvedWorld);
    ImGui::BeginDisabled(!s.curvedWorld);
    ImGui::SliderFloat("Radio del planeta", &s.planetRadius, 24.0f, 4000.0f, "%.0f bloques", ImGuiSliderFlags_Logarithmic);
    ImGui::EndDisabled();
    if (s.curvedWorld && st.curveStatus != "activo" && st.curveStatus != "sin usar")
      ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.3f, 1.0f), "Mundo esférico: %s", st.curveStatus.c_str());
    help("Curva la vista como un planeta pequeño con lo que miras arriba (bajo el pivote; en los modos de\n"
         "paseo, bajo tus pies): todo baja según la distancia a ese punto (estructura, océano y nubes por\n"
         "igual) y el horizonte pasa a ser el borde del\n"
         "planeta. Solo se curva lo que ve la cámara (y sus reflejos en el agua); la luz y las sombras se\n"
         "calculan en el mundo plano, así que no cambian. Radio más pequeño = curva más fuerte.");
  }

  // --- Niebla ----------------------------------------------------------------------
  if (ImGui::CollapsingHeader("Niebla")) {
    ImGui::Checkbox("Niebla volumétrica", &s.fogEnabled);
    ImGui::SliderFloat("Densidad", &s.fogDensity, 0.0005f, 0.1f, "%.4f", ImGuiSliderFlags_Logarithmic);
    ImGui::ColorEdit3("Color niebla", &s.fogColor.x, ImGuiColorEditFlags_Float);
    ImGui::SliderFloat("Haces hacia el sol", &s.fogAnisotropy, 0.0f, 0.95f, "%.2f");
    ImGui::SliderFloat("Caída con la altura", &s.fogFalloff, 0.0f, 256.0f, s.fogFalloff > 0.0f ? "%.0f bloques" : "homogénea");
    ImGui::SliderFloat("Altura base", &s.fogBaseY, -64.0f, 320.0f, "Y %.1f");
    ImGui::SliderFloat("Intensidad de los rayos", &s.fogSunScale, 0.0f, 12.0f, "%.1f");
    ImGui::SliderFloat("Neblina", &s.fogHaze, 0.0f, 1.0f, "%.2f");
    ImGui::SliderFloat("Irregularidad", &s.fogPatchiness, 0.0f, 1.0f, "%.2f");
    help("Luz volumétrica (como Sildurs): a lo largo de cada rayo de cámara se mira en 16 pasos si\n"
         "la niebla está al sol o a la sombra de los bloques, y eso dibuja los rayos de luz (god\n"
         "rays) casi sin ruido, desde cualquier ángulo.\n"
         "\"Haces hacia el sol\": cuánto se concentra la luz alrededor del sol (0 = igual desde\n"
         "cualquier ángulo). La densidad vale \"Densidad\" en la altura base y cae a 1/e cada\n"
         "\"Caída\" bloques al subir (la altura base se ajusta a la escena al cargarla).\n"
         "\"Intensidad de los rayos\" aclara la niebla al sol. \"Neblina\" decide cuánto tapa la\n"
         "niebla el paisaje y cuánta luz del cielo recibe (0 = solo los rayos, paisaje limpio;\n"
         "1 = niebla física). \"Irregularidad\" reparte la niebla en bancos y jirones en vez de\n"
         "una capa uniforme. Solo en lo que ve la cámara.");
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
    ImGui::Checkbox("Sombras pixel art", &s.pixelLighting);
    help("La luz (sol, cielo, emisivos y rebotes) se calcula una vez por texel de 1/16 de bloque:\n"
         "cada píxel de la textura queda entero en luz o en sombra y el borde de las sombras\n"
         "sigue la rejilla de las texturas. Solo en caras alineadas con los ejes.");
    ImGui::SliderFloat("Bordes iluminados", &s.edgeHighlight, 0.0f, 2.0f, s.edgeHighlight > 0.0f ? "%.2f" : "no");
    ImGui::BeginDisabled(s.edgeHighlight <= 0.0f);
    ImGui::SliderInt("Grosor del borde", &s.edgeWidth, 1, 8, "%d px");
    ImGui::EndDisabled();
    help("Como el modo \"Dungeons\" de Super Duper Vanilla: los cantos convexos y las siluetas\n"
         "se aclaran (1 = el doble de brillo) en una línea de grosor fijo en pantalla.\n"
         "Las juntas entre bloques al mismo nivel y las esquinas interiores no se marcan.");
  }

  // --- Agua --------------------------------------------------------------------------
  if (ImGui::CollapsingHeader("Agua", ImGuiTreeNodeFlags_DefaultOpen)) {
    ImGui::Checkbox("Agua realista", &s.waterReflective);
    help("Activado: superficie con olas, reflejos y refracción (Fresnel, IOR 1.33), cáusticas en el fondo\n"
         "y un volumen que absorbe y dispersa la luz. Desactivado: lámina semitransparente teñida\n"
         "(el océano siempre usa el agua realista).");
    ImGui::BeginDisabled(!s.waterReflective && !s.ocean);
    {
      const char* styles[] = {"Realista", "Cozy / anime"};
      int style = s.waterStyle;
      if (ImGui::Combo("Estilo", &style, styles, 2)) applyWaterStyle(s, style);
      help("Realista: cáusticas físicas de las olas y destellos del sol reales.\n"
           "Cozy / anime: agua turquesa, red de cáusticas blancas, destellos en estrella y espuma en la\n"
           "orilla. Cambiar de estilo pone sus valores por defecto en los ajustes de abajo.");
      ImGui::Checkbox("Agua pixel art", &s.waterPixelArt);
      help("Toda el agua (olas, reflejos, espuma, cascadas y cáusticas del fondo) en píxeles del mismo\n"
           "tamaño que los de las texturas de los bloques (16 por bloque), con tramado en vez de degradados.");
    }
    ImGui::ColorEdit3("Color del agua", &s.waterColor.x, ImGuiColorEditFlags_Float);
    help("Color que toma la luz al atravesar el agua (a la distancia de 'Claridad').");
    ImGui::SliderFloat("Claridad", &s.waterClarity, 1.0f, 64.0f, "%.1f bloques", ImGuiSliderFlags_Logarithmic);
    help("Distancia a la que el agua toma su color. Poca = agua profunda/oscura; mucha = transparente.");
    ImGui::SliderFloat("Turbidez", &s.waterTurbidity, 0.0f, 1.5f, "%.2f");
    help("Luz que dispersa el propio volumen de agua: 0 = cristalina (se ve el fondo o negro si es\n"
         "profunda); más = azul lechoso y rayos de luz bajo el agua.");
    ImGui::SliderFloat("Olas", &s.waveStrength, 0.0f, 1.0f, "%.2f");
    help("Pendiente de las olas. 0 = espejo. También controla la fuerza de las cáusticas y la altura del oleaje del océano (la superficie sube y baja).");
    ImGui::SliderFloat("Tamaño de olas", &s.waveScale, 1.0f, 32.0f, "%.1f bloques", ImGuiSliderFlags_Logarithmic);
    help("Longitud de las olas dominantes (hay oleaje más largo y suave, y rizos más pequeños).");
    ImGui::SliderFloat("Cáusticas", &s.waterCaustics, 0.0f, 2.0f, "%.2f");
    help("Luz concentrada por las olas sobre el fondo y en el agua.");
    ImGui::SliderFloat("Espuma", &s.waterFoam, 0.0f, 1.0f, "%.2f");
    help("Espuma blanca donde el agua toca bloques sólidos (orillas, paredes, rocas).");
    ImGui::SliderFloat("Crestas de espuma", &s.waterWhitecaps, 0.0f, 1.0f, "%.2f");
    help("Espuma tenue y estelas en las crestas del oleaje del océano.");
    ImGui::SliderFloat("Orilla clara", &s.waterShore, 0.0f, 1.0f, "%.2f");
    help("Franja de agua clara con borde nítido donde el agua es poco profunda. Más = franja más ancha.");
    ImGui::SliderFloat("Cascadas", &s.waterFalls, 0.0f, 1.0f, "%.2f");
    help("Vetas blancas en el agua que cae o corre por pendientes, y espuma al pie de las cascadas.");
    ImGui::BeginDisabled(s.waterStyle != 1);
    ImGui::SliderFloat("Destellos", &s.waterSparkles, 0.0f, 1.0f, "%.2f");
    help("Destellos en estrella donde las olas reflejan el sol (solo estilo cozy).");
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    ImGui::Separator();
    ImGui::Checkbox("Océano", &s.ocean);
    help("Plano de agua infinito a la altura elegida: rellena todo lo que quede por debajo (el agua\n"
         "de bloques por debajo de su superficie pasa a formar parte del océano).");
    ImGui::BeginDisabled(!s.ocean);
    {
      // Rango: la altura de la escena cargada (con margen); sin escena, la de un mundo de Minecraft
      float lo = st.hasScene ? std::floor(st.sceneMinY) - 8.0f : -64.0f;
      float hi = st.hasScene ? std::ceil(st.sceneMaxY) + 8.0f : 320.0f;
      ImGui::SliderFloat("Altura del océano (Y)", &s.oceanY, lo, hi, "%.2f");
      help("Y de la superficie del agua. En Minecraft el mar está a Y 63 (superficie en 62.9).");
    }
    ImGui::EndDisabled();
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
    float focal = s.focalLengthMm();
    if (ImGui::SliderFloat("Distancia focal", &focal, 8.0f, 300.0f, "%.0f mm", ImGuiSliderFlags_Logarithmic))
      s.setFocalLengthMm(focal);
    help("Como en Blender, con un sensor full frame de 24 mm de alto: es lo mismo que el FOV vertical.");
    ImGui::SliderFloat("FOV", &s.fov, 10.0f, 120.0f, "%.0f°");
    ImGui::Checkbox("Profundidad de campo", &s.dof);
    help("Lente fina: 1 bloque = 1 m. Con f-stop bajos (f/0.05) una construcción se ve como una maqueta;\n"
         "los de una cámara real (f/1.4 en adelante) apenas desenfocan a escala de bloques.");
    ImGui::BeginDisabled(!s.dof);
    ImGui::SliderFloat("f-stop", &s.fStop, 0.01f, 4.0f, "f/%.3g", ImGuiSliderFlags_Logarithmic);
    if (s.dof) ImGui::TextDisabled("Radio de la lente: %.3g bloques", s.lensRadius());
    {
      const int prev = s.blades;
      ImGui::SliderInt("Aspas", &s.blades, 0, 16, s.blades < 3 ? "redonda" : "%d");
      if (s.blades > 0 && s.blades < 3) s.blades = prev >= 3 ? 0 : 3;  // 1 y 2 aspas no son un polígono
    }
    ImGui::BeginDisabled(s.blades < 3);
    ImGui::SliderFloat("Rotación de aspas", &s.bladeRotation, -180.0f, 180.0f, "%.0f°");
    ImGui::EndDisabled();
    ImGui::SliderFloat("Ratio", &s.apertureRatio, 0.25f, 4.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
    help("Anamórfico: 1 = bokeh redondo; otro valor lo estira (como el Ratio de Blender).");
    // PARA CLAUDE (2026-12-21, Bryan): opt-in al doble trace; apagado por defecto.
    ImGui::Checkbox("Recomposición post render", &s.dofRecompose);
    help("AVISO: con pases PSD/EXR y profundidad de campo, el render tardará el DOBLE de tiempo.\n"
         "Traza dos veces: una física con lente (PNG idéntico a la preview) y una estenopeica\n"
         "para los pases nítidos, y añade la capa «DOF final» cuyo slider de opacidad ajusta\n"
         "el DOF en post (100% = preview, 0% = nítido).\n"
         "Apagado: un solo trace físico como siempre, sin capa slider; los pases llevan el DOF\n"
         "horneado y la capa dof (máscara de enfoque) se conserva igual, sale de la profundidad.");
    ImGui::EndDisabled();
    if (s.focusMode == 1) {
      ImGui::Text("Enfoque fijo en (%.1f, %.1f, %.1f)", s.focusPoint.x, s.focusPoint.y, s.focusPoint.z);
      ImGui::SameLine();
      if (ImGui::SmallButton("Soltar")) s.focusMode = 0;
      if (!st.focusStatus.empty()) ImGui::TextWrapped("%s", st.focusStatus.c_str());
    }
    if (ImGui::SliderFloat("Distancia de enfoque", &s.focusDistance, 0.1f, 1000.0f, "%.2f", ImGuiSliderFlags_Logarithmic))
      s.focusMode = 0;  // a mano: deja de seguir el punto
    help("Clic (sin arrastrar) sobre la imagen: fija el enfoque en ese punto del mundo; al mover la cámara\n"
         "la distancia lo sigue. Cada toma guarda su propio enfoque.");
    ImGui::SliderFloat("Clip start", &s.clipStart, 0.0f, 100.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
    ImGui::SliderFloat("Clip end", &s.clipEnd, 1.0f, 100000.0f, s.clipEnd >= 99999.0f ? "sin límite" : "%.0f",
                       ImGuiSliderFlags_Logarithmic);
    help("Lo que queda más cerca que el clip start o más lejos que el clip end no lo ve la cámara\n"
         "(se ve lo de detrás o el cielo). Distancias en el eje de la cámara, en bloques.");
    s.clipEnd = std::max(s.clipEnd, s.clipStart + 0.01f);
    ImGui::SliderFloat("Velocidad WASD", &s.moveSpeed, 0.1f, 10.0f, "%.1f", ImGuiSliderFlags_Logarithmic);
    ImGui::DragFloat3("Pivote", &cam.target.x, 0.1f);
    ImGui::DragFloat("Distancia", &cam.distance, 0.1f, 0.5f, 4000.0f);
    ImGui::TextDisabled("Como Blender: central orbitar, Shift+central desplazar, Ctrl+central dolly\n"
                        "Rueda: zoom al cursor  Izq: orbitar / clic enfocar  Der: desplazar\n"
                        "Teclado num.: 1/3/7 vistas (Ctrl opuesta), 4/6/8/2 girar 15°, +/- zoom\n"
                        "Shift+º (`): Walk  WASD/QE: mover  Shift: rápido\n"
                        "Muñeco (arriba izq.): como Minecraft, doble Espacio volar/caminar, Esc o Win sale\n"
                        "Tab: ocultar panel  P: captura  F/Inicio: encuadrar");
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
    ImGui::Checkbox("Guardar ajustes en el PNG", &s.exportMetadata);
    help("Escena, zona, cámara, enfoque y todos los ajustes dentro del PNG: arrástralo a mcrt para volver a ese render.");
    ImGui::Checkbox("Exportar también PSD y EXR con pases", &s.exportPasses);
    help("Junto al PNG, un PSD de 32 bits (lineal) con los pases de luz: difuso, glossy y transmisión (directo e\n"
         "indirecto), volumen, nubes, emisión y entorno. En modo Sobreexponer lineal (añadir) suman la imagen antes\n"
         "del tonemapping; arriba va la imagen final de mcrt y debajo, ocultas, albedo, normal y profundidad.\n"
         "Y un EXR multicapa (half) que Krita abre ya reconstruido. Con OptiX, capas OptiX (+)/(-) con su diferencia;\n"
         "con bloom, su capa. El look del PNG va en un .cube + .ocio (Krita: Gestión de LUT, solo en pantalla).\n"
         "Para el PNG final tras editar: exporta desde Krita a EXR y arrástralo a mcrt (aplica el look y guarda _look.png).\n"
         "Con «Recomposición post render» (Cámara) y DOF, las capas salen NÍTIDAS con capa slider y el render tarda el doble;\n"
         "sin ella, un solo trace físico y los pases llevan el DOF horneado. El PNG siempre es el de la preview.\n"
         "La capa dof (solo dentro del PSD/EXR): RGB centrado en el foco (0.5, cerca blanco, lejos negro) para Lens Blur,\n"
         "y su alfa es la cantidad de blur para usar como máscara en Krita. La oclusión ambiental va como capa para multiplicar.");
    ImGui::Checkbox("Nombre de la toma en una esquina", &s.exportShotName);
    help("Quema el nombre de la toma activa en la esquina inferior izquierda del PNG y el JPG, para\n"
         "preseleccionar de un vistazo. Los pases PSD/EXR salen limpios, sin el nombre.");
    {
      const char* ditherModes[] = {"Sin dithering", "Blue noise 512", "Floyd-Steinberg",
                                   "Blue noise 512 + Floyd-Steinberg"};
      int ditherIdx = int(s.exportDither);
      if (ImGui::Combo("Dithering PNG/JPG", &ditherIdx, ditherModes, kExportDitherCount))
        s.exportDither = ExportDither(ditherIdx);
      help("Cómo se cuantiza a 8 bits el PNG y el JPG finales: el dithering rompe el banding\n"
           "de cielos, niebla y degradados suaves. Blue noise 512 es el recomendado. El PSD\n"
           "(32 bits) y el EXR (half) guardan flotante: no llevan dithering, no lo necesitan.");
    }
    ImGui::BeginDisabled(!st.hasScene || st.exporting);
    char exportText[64];
    if (st.shotCount > 1)
      std::snprintf(exportText, sizeof(exportText), "Exportar PNG + JPG (%d tomas)...", st.shotCount);
    else
      std::snprintf(exportText, sizeof(exportText), "Exportar PNG + JPG...");
    if (ImGui::Button(exportText)) req.exportPng = true;
    if (st.shotCount > 1 && ImGui::IsItemHovered())
      ImGui::SetTooltip("Sale un popup con todas las tomas seleccionadas (clic y arrastra para des-seleccionar varias);\nun PNG y un JPG por toma elegida, cada uno con su cámara y sus ajustes");
    ImGui::SameLine();
    if (ImGui::Button("Captura rápida")) req.quickScreenshot = true;
    ImGui::EndDisabled();
    if (st.exporting) {
      ImGui::ProgressBar(st.exportProgress, ImVec2(-1, 0), st.exportLabel.empty() ? "Exportando..." : st.exportLabel.c_str());
      if (ImGui::Button("Cancelar render###cancelarSeccionExportar")) req.cancelExport = true;  // PARA CLAUDE: ID unico, ver barra de estado
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Para el render en curso y el lote; las tomas ya exportadas se quedan");
    }
    if (ImGui::Button("Guardar preset...")) req.savePresetAs = true;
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
  if (ImGui::CollapsingHeader("Nerd statistics")) {
    if (ImGui::Button("Copiar estadísticas")) ImGui::SetClipboardText(nerdStatsText(st).c_str());
    ImGui::SameLine();
    ImGui::TextDisabled("(para un equipo técnico / nube)");
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted(nerdStatsText(st).c_str());
    ImGui::PopTextWrapPos();
  }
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
    // Los packs no se redistribuyen (sus licencias no lo permiten): solo el enlace a su página oficial
    ImGui::TextUnformatted("Texture packs: mcrt no incluye ninguno. Cada pack es de sus autores y se usa bajo sus "
                           "términos; descárgalo de su página y déjalo en la carpeta texture-packs junto al programa "
                           "o en .minecraft\\resourcepacks. Probado con:");
    ImGui::Bullet();
    ImGui::TextLinkOpenURL("Bare Bones PBR", "https://www.curseforge.com/minecraft/texture-packs/bare-bones-pbr-x128");
    ImGui::Bullet();
    ImGui::TextLinkOpenURL("Vanilla Mashup (PBR)", "https://modrinth.com/resourcepack/vanilla-mashup-pbr");
    ImGui::Separator();
    ImGui::TextUnformatted("Efectos inspirados en shaders de Minecraft (gracias a sus autores):");
    ImGui::Bullet();
    ImGui::TextLinkOpenURL("Rethinking Voxels", "https://modrinth.com/shader/rethinking-voxels");
    ImGui::SameLine(0.0f, 0.0f);
    ImGui::TextUnformatted(" (gri573): nubes estilizadas");
    ImGui::Bullet();
    ImGui::TextLinkOpenURL("Super Duper Vanilla", "https://modrinth.com/shader/super-duper-vanilla");
    ImGui::SameLine(0.0f, 0.0f);
    ImGui::TextUnformatted(" (Eldeston): bordes iluminados, modo \"Dungeons\"");
    ImGui::Bullet();
    ImGui::TextLinkOpenURL("Sildur's Vibrant Shaders", "https://sildurs-shaders.github.io");
    ImGui::SameLine(0.0f, 0.0f);
    ImGui::TextUnformatted(" (Sildur): luz volumétrica");
    ImGui::Separator();
    ImGui::TextUnformatted("NOT AN OFFICIAL MINECRAFT PRODUCT. NOT APPROVED BY OR ASSOCIATED WITH MOJANG OR MICROSOFT.");
    ImGui::TextDisabled("Las texturas de Minecraft no se incluyen: se descargan al convertir y se guardan en caché local.");
    ImGui::PopTextWrapPos();
  }
  ImGui::End();
}

}  // namespace mcrt
