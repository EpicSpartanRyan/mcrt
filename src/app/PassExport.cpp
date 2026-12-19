#include "app/PassExport.h"

#include "app/ExrWriter.h"
#include "app/LookLut.h"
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

bool exportPassesPsd(const VulkanContext& ctx, PathTracer& tracer, RenderTarget& t, const gpu::PostParams& pp,
                     const std::string& psdPath, const std::string& exrPath, PassCheck& check, std::string& error) {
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
  std::vector<float> beauty(n * 3, 0.0f);  // suma de los pases (HDR, antes de la exposición)
  for (int p = 0; p < PASS_COUNT; ++p)
    for (size_t i = 0; i < n * 3; ++i) beauty[i] += passes[size_t(p) * n * 3 + i];
  std::vector<float> composite = beauty;    // lo que entra al tonemap (sin la exposición)

  // OptiX: diferencia denoised - pases, partida en lo que suma y lo que resta (las capas no llevan negativos)
  std::vector<float> optixAdd, optixSub;
  if (pp.inputScale > 0.0f && t.optixOut.image) {
    std::vector<float> dn;
    readImageFloat4(ctx, t.optixOut, dn);
    optixAdd.assign(n * 3, 0.0f);
    optixSub.assign(n * 3, 0.0f);
    for (size_t i = 0; i < n; ++i)
      for (int c = 0; c < 3; ++c) {
        const float d = dn[i * 4 + c] * pp.inputScale - beauty[i * 3 + c];
        (d > 0.0f ? optixAdd : optixSub)[i * 3 + c] = std::fabs(d);
        composite[i * 3 + c] += d;
      }
    PsdLayer a, b;
    a.name = "OptiX (+)";
    a.rgb = optixAdd.data();
    std::memcpy(a.blend, "lddg", 5);
    b.name = "OptiX (-)";
    b.rgb = optixSub.data();
    std::memcpy(b.blend, "fsub", 5);
    layers.push_back(a);
    layers.push_back(b);
    check.optix = true;
  }

  // Bloom: post.comp lo suma tras la exposición (c*2^EV + bloom*intensidad); aquí, en el espacio de los pases
  const float ex = std::exp2(pp.exposure);
  std::vector<float> bloom;
  if (pp.bloomIntensity > 0.0f && t.bloomUp[0].image) {
    std::vector<float> bl;
    readImageFloat4(ctx, t.bloomUp[0], bl);
    const int bw = int(t.bloomUp[0].extent.width), bh = int(t.bloomUp[0].extent.height);
    const float k = pp.bloomIntensity / ex;
    bloom.assign(n * 3, 0.0f);
    for (uint32_t y = 0; y < h; ++y)
      for (uint32_t x = 0; x < w; ++x) {  // bilineal con borde fijo, como el sampler del post
        const float fx = (float(x) + 0.5f) / float(w) * bw - 0.5f, fy = (float(y) + 0.5f) / float(h) * bh - 0.5f;
        const int x0 = int(std::floor(fx)), y0 = int(std::floor(fy));
        const float ax = fx - float(x0), ay = fy - float(y0);
        auto at = [&](int xx, int yy, int c) {
          xx = std::clamp(xx, 0, bw - 1), yy = std::clamp(yy, 0, bh - 1);
          return bl[(size_t(yy) * bw + xx) * 4 + c];
        };
        for (int c = 0; c < 3; ++c) {
          const float v = (at(x0, y0, c) * (1 - ax) + at(x0 + 1, y0, c) * ax) * (1 - ay) +
                          (at(x0, y0 + 1, c) * (1 - ax) + at(x0 + 1, y0 + 1, c) * ax) * ay;
          const size_t q = (size_t(y) * w + x) * 3 + c;
          bloom[q] = v * k;
          composite[q] += v * k;
        }
      }
    PsdLayer L;
    L.name = "Bloom";
    L.rgb = bloom.data();
    std::memcpy(L.blend, "lddg", 5);
    layers.push_back(L);
    check.bloom = true;
  }

  // Arriba, oculta, la imagen final del PNG pasada a lineal: al abrir se ve la reconstruida, sin tocar nada
  std::vector<uint8_t> ldr;
  readImageRgba(ctx, t.ldr, ldr);
  std::vector<float> fin(n * 3);
  for (size_t i = 0; i < n; ++i)
    for (int c = 0; c < 3; ++c) {
      const float v = ldr[i * 4 + c] / 255.0f;
      fin[i * 3 + c] = v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
    }
  PsdLayer top;
  top.name = "Final mcrt";
  top.rgb = fin.data();
  top.visible = false;
  layers.push_back(top);

  // Look (LUT): la reconstrucción con el LUT debe dar el PNG. Se mide el port exacto y el LUT interpolado.
  const std::vector<float> lut = buildLookLut(pp);
  double sumExact = 0.0, sumLut = 0.0;
  for (size_t i = 0; i < n; ++i) {
    const glm::vec3 c(composite[i * 3], composite[i * 3 + 1], composite[i * 3 + 2]);
    const glm::vec3 png(ldr[i * 4] / 255.0f, ldr[i * 4 + 1] / 255.0f, ldr[i * 4 + 2] / 255.0f);
    const glm::vec3 e = glm::abs(postLook(pp, c * ex) - png) * 255.0f;
    const glm::vec3 l = glm::abs(applyLookLut(lut, c) - png) * 255.0f;
    check.lookExactMax = std::max(check.lookExactMax, std::max(e.x, std::max(e.y, e.z)));
    check.lookLutMax = std::max(check.lookLutMax, std::max(l.x, std::max(l.y, l.z)));
    sumExact += e.x + e.y + e.z;
    sumLut += l.x + l.y + l.z;
  }
  check.lookExactMean = float(sumExact / double(n * 3));
  check.lookLutMean = float(sumLut / double(n * 3));

  if (!writePsd32(psdPath, w, h, layers, composite.data(), error)) return false;
  if (exrPath.empty()) return true;
  std::vector<ExrLayer> exl = {{"", composite.data(), "normal", false}};
  for (const PsdLayer& L : layers)
    exl.push_back({L.name, L.rgb,
                   std::memcmp(L.blend, "lddg", 4) == 0   ? "add"
                   : std::memcmp(L.blend, "fsub", 4) == 0 ? "subtract"
                                                          : "normal",
                   L.visible});
  if (!writeExrLayers(exrPath, w, h, exl, error)) {
    error = "EXR: " + error;
    return false;
  }
  // El look para OCIO (Krita, Blender, Nuke...): el .cube y la config, con el mismo nombre que el EXR
  const std::string base = exrPath.substr(0, exrPath.size() - 4);
  const std::string cube = base + "_look.cube";
  const std::string cubeName = cube.substr(cube.find_last_of("/\\") + 1);
  if (!writeLookCube(cube, lut, pp, error) || !writeLookOcio(base + ".ocio", cubeName, error)) {
    error = "look: " + error;
    return false;
  }
  return true;
}

}  // namespace mcrt
