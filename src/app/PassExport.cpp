#include "app/PassExport.h"

#include "app/ExrWriter.h"
#include "app/PsdWriter.h"
#include "renderer/ImageExport.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace mcrt {

std::string passesPsdPath(const std::string& pngPath) {
  std::string base = pngPath;
  const size_t dot = base.find_last_of('.');
  const size_t slash = base.find_last_of("/\\");
  if (dot != std::string::npos && (slash == std::string::npos || dot > slash)) base.resize(dot);
  return base + "_pases.psd";
}

std::string passesExrPath(const std::string& pngPath) {
  std::string p = passesPsdPath(pngPath);
  return p.substr(0, p.size() - 4) + ".exr";
}

bool exportPassesPsd(const VulkanContext& ctx, PathTracer& tracer, RenderTarget& t, const std::string& psdPath,
                     const std::string& exrPath, PassCheck& check, std::string& error) {
  const uint32_t w = t.renderSize.width, h = t.renderSize.height;
  if (t.outputSize.width != w || t.outputSize.height != h) {
    error = "la imagen final y los pases tienen tamaños distintos";
    return false;
  }
  const size_t n = size_t(w) * h;
  std::vector<float> passes;
  if (!tracer.readPasses(t, passes, error)) return false;

  // Comprobación: los pases suman la imagen acumulada (antes del tonemap)
  std::vector<float> img;
  readImageFloat4(ctx, t.accum, img);
  double absDiff = 0.0, absImg = 0.0;
  check = PassCheck{};
  for (size_t i = 0; i < n; ++i) {
    const float cnt = img[i * 4 + 3] > 0.0f ? img[i * 4 + 3] : 1.0f;
    for (int c = 0; c < 3; ++c) {
      float s = 0.0f;
      for (int p = 0; p < PASS_COUNT; ++p) s += passes[(size_t(p) * n + i) * 3 + c];
      const float v = img[i * 4 + c] / cnt;
      const float d = std::fabs(s - v);
      check.maxErr = std::max(check.maxErr, d);
      absDiff += d;
      absImg += std::fabs(v);
    }
  }
  check.relErr = absImg > 0.0 ? float(absDiff / absImg) : 0.0f;

  std::vector<PsdLayer> layers;
  std::vector<std::vector<float>> util(4, std::vector<float>(n * 3, 0.0f));
  {  // Utilidades (ocultas): albedo, color glossy, normal, profundidad
    std::vector<float> a, s, nm, d;
    readImageFloat4(ctx, t.albedo, a);
    readImageFloat4(ctx, t.specAlbedo, s);
    readImageFloat4(ctx, t.normal, nm);
    readImageFloat4(ctx, t.depth, d);
    float dMin = 1e30f, dMax = 0.0f;
    for (size_t i = 0; i < n; ++i)
      if (d[i * 4] > 0.0f && d[i * 4] < 1e8f) dMin = std::min(dMin, d[i * 4]), dMax = std::max(dMax, d[i * 4]);
    const float dRange = dMax > dMin ? dMax - dMin : 1.0f;
    for (size_t i = 0; i < n; ++i) {
      const float dv = d[i * 4];
      const float dn = (dv > 0.0f && dv < 1e8f) ? 1.0f - (dv - dMin) / dRange : 0.0f;  // cerca = blanco
      for (int c = 0; c < 3; ++c) {
        util[0][i * 3 + c] = a[i * 4 + c];
        util[1][i * 3 + c] = s[i * 4 + c];
        util[2][i * 3 + c] = 0.5f + 0.5f * nm[i * 4 + c];
        util[3][i * 3 + c] = dn;
      }
    }
    const char* names[4] = {"Profundidad", "Normal", "Color glossy", "Albedo"};
    const int order[4] = {3, 2, 1, 0};
    for (int k = 0; k < 4; ++k) {
      PsdLayer L;
      L.name = names[k];
      L.rgb = util[order[k]].data();
      L.visible = false;
      layers.push_back(L);
    }
  }
  const char* passNames[PASS_COUNT] = {"Difuso directo",      "Difuso indirecto",       "Glossy directo",
                                       "Glossy indirecto",    "Transmisión directa",    "Transmisión indirecta",
                                       "Volumen (niebla)",    "Nubes",                  "Emisión",
                                       "Entorno"};
  for (int p = 0; p < PASS_COUNT; ++p) {
    PsdLayer L;
    L.name = passNames[p];
    L.rgb = passes.data() + size_t(p) * n * 3;
    std::memcpy(L.blend, "lddg", 5);
    layers.push_back(L);
  }
  // Arriba, la imagen final del PNG (tonemap, bloom, etc.) pasada a lineal
  std::vector<uint8_t> ldr;
  readImageRgba(ctx, t.ldr, ldr);
  std::vector<float> fin(n * 3);
  for (size_t i = 0; i < n; ++i)
    for (int c = 0; c < 3; ++c) {
      const float v = ldr[i * 4 + c] / 255.0f;
      fin[i * 3 + c] = v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
    }
  // Oculta: al abrir se ve la imagen reconstruida con los pases, sin tocar nada
  PsdLayer top;
  top.name = "Final mcrt";
  top.rgb = fin.data();
  top.visible = false;
  layers.push_back(top);
  std::vector<float> beauty(n * 3, 0.0f);  // suma de los pases (HDR, antes del tonemap)
  for (int p = 0; p < PASS_COUNT; ++p)
    for (size_t i = 0; i < n * 3; ++i) beauty[i] += passes[size_t(p) * n * 3 + i];
  if (!writePsd32(psdPath, w, h, layers, beauty.data(), error)) return false;
  if (exrPath.empty()) return true;
  std::vector<ExrLayer> ex = {{"", beauty.data(), false, false}};
  for (const PsdLayer& L : layers) ex.push_back({L.name, L.rgb, std::memcmp(L.blend, "lddg", 4) == 0, L.visible});
  if (!writeExrLayers(exrPath, w, h, ex, error)) {
    error = "EXR: " + error;
    return false;
  }
  return true;
}

}  // namespace mcrt
