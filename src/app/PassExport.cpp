#include "app/PassExport.h"

#include "app/ExrWriter.h"
#include "app/LookLut.h"
#include "app/PsdWriter.h"
#include "convert/Process.h"
#include "renderer/ImageExport.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>

#include <miniz.h>

namespace mcrt {

namespace {
// PNG gris+alfa de 16 bits (sidecars dof/AO): valores exactos sin conversion HDR, para pegar el
// dof como canal alfa en Photoshop/Krita. PARA CLAUDE (2026-12-21): stb_image_write solo da 8 bits,
// por eso este escritor minimo con miniz (ya enlazado). Filtro 0 por linea, big-endian como manda PNG.
bool writePng16GrayAlpha(const std::string& path, uint32_t w, uint32_t h, const float* gray,
                         const float* alpha, std::string& error) {
  std::vector<uint8_t> raw;
  raw.reserve(size_t(h) * (1 + size_t(w) * 4));
  auto put16 = [&](float v) {
    const uint16_t u = uint16_t(std::lround(std::clamp(v, 0.0f, 1.0f) * 65535.0f));
    raw.push_back(uint8_t(u >> 8));
    raw.push_back(uint8_t(u));
  };
  for (uint32_t y = 0; y < h; ++y) {
    raw.push_back(0);
    for (uint32_t x = 0; x < w; ++x) {
      const size_t i = size_t(y) * w + x;
      put16(gray[i * 3]);
      put16(alpha ? alpha[i] : 1.0f);
    }
  }
  mz_ulong len = mz_compressBound(mz_ulong(raw.size()));
  std::vector<uint8_t> z(len);
  if (mz_compress2(z.data(), &len, raw.data(), mz_ulong(raw.size()), 6) != MZ_OK) {
    error = "no se pudo comprimir " + path;
    return false;
  }
  z.resize(len);
  std::vector<uint8_t> o = {137, 80, 78, 71, 13, 10, 26, 10};
  auto chunk = [&](const char* type, const std::vector<uint8_t>& data) {
    for (int s = 24; s >= 0; s -= 8) o.push_back(uint8_t(uint32_t(data.size()) >> s));
    const size_t crcAt = o.size();
    o.insert(o.end(), type, type + 4);
    o.insert(o.end(), data.begin(), data.end());
    const mz_ulong crc = mz_crc32(mz_crc32(0, nullptr, 0), o.data() + crcAt, mz_ulong(4 + data.size()));
    for (int s = 24; s >= 0; s -= 8) o.push_back(uint8_t(uint32_t(crc) >> s));
  };
  std::vector<uint8_t> ihdr;
  for (int s = 24; s >= 0; s -= 8) ihdr.push_back(uint8_t(w >> s));
  for (int s = 24; s >= 0; s -= 8) ihdr.push_back(uint8_t(h >> s));
  ihdr.insert(ihdr.end(), {16, 4, 0, 0, 0});  // 16 bits, gris+alfa
  chunk("IHDR", ihdr);
  chunk("IDAT", z);
  chunk("IEND", {});
  std::ofstream f(u8path(path), std::ios::binary);
  if (!f.write(reinterpret_cast<const char*>(o.data()), std::streamsize(o.size()))) {
    error = "no se pudo escribir " + path;
    return false;
  }
  return true;
}
}  // namespace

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
                     const PassCamera& cam, const std::string& psdPath, const std::string& exrPath,
                     PassCheck& check, std::string& error) {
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
  std::vector<std::vector<float>> util(6, std::vector<float>(n * 3, 0.0f));
  std::vector<float> depthAlpha;
  float dofZMin = 0.0f, dofZMax = 0.0f, dofFocus = 20.0f;
  {  // Utilidades (ocultas): albedo, color glossy, normal, profundidad, dof, oclusión ambiental
    std::vector<float> a, s, nm, d;
    readImageFloat4(ctx, t.albedo, a);
    readImageFloat4(ctx, t.specAlbedo, s);
    readImageFloat4(ctx, t.normal, nm);
    readImageFloat4(ctx, t.depth, d);
    float dMin = 1e30f, dMax = 0.0f;
    for (size_t i = 0; i < n; ++i)
      if (d[i * 4] > 0.0f && d[i * 4] < 1e8f) dMin = std::min(dMin, d[i * 4]), dMax = std::max(dMax, d[i * 4]);
    if (dMax == 0.0f) dMin = 0.0f;  // cuadro entero de cielo
    const float dRange = dMax > dMin ? dMax - dMin : 1.0f;
    // PARA CLAUDE (2026-12-21, correccion de Bryan el mismo dia): la capa "dof" es RELATIVA al
    // cuadro, no calibrada a 0.5: el pixel mas cercano a la camara = blanco puro (1), el mas
    // lejano = negro puro (0), lineal en la distancia sobre el eje de la camara, y el cielo
    // (distancia infinita, sin hit) va TRANSPARENTE (alfa 0) en PSD, EXR y sidecar. La capa
    // "Profundidad" usa el mismo mapeo y el mismo alfa. El foco ya no es 0.5: su valor relativo
    // va en el sidecar <base>_dof.txt (con zMin/zMax, foco y radio de lente) para poner el
    // Blur Focal Distance de Lens Blur / el focal point en Krita y mover el radio como slider.
    // Todos los pases salen NITIDOS: con pases activados la exportacion traza estenopeica
    // (lensRadius 0 en App/Headless), porque el jitter de lente en los rayos primarios emborronaba
    // cada pase y cada guia; el blur lo pone esta mascara en post, no el render.
    const float focus = cam.focusDistance > 0.01f ? cam.focusDistance : 20.0f;
    const float tanHalf = std::tan(glm::radians(std::clamp(cam.fovY, 1.0f, 179.0f)) * 0.5f);
    const float focalPx = 0.5f * float(h) / std::max(tanHalf, 1e-4f);
    depthAlpha.assign(n, 0.0f);
    dofZMin = dMin, dofZMax = dMax, dofFocus = focus;
    for (size_t i = 0; i < n; ++i) {
      const float dv = d[i * 4];
      const bool hit = dv > 0.0f && dv < 1e8f;
      const float dn = hit ? 1.0f - (dv - dMin) / dRange : 0.0f;  // cerca = blanco, lejos = negro
      depthAlpha[i] = hit ? 1.0f : 0.0f;                           // cielo transparente
      for (int c = 0; c < 3; ++c) {
        util[0][i * 3 + c] = a[i * 4 + c];
        util[1][i * 3 + c] = s[i * 4 + c];
        util[2][i * 3 + c] = 0.5f + 0.5f * nm[i * 4 + c];
        util[3][i * 3 + c] = dn;
        util[4][i * 3 + c] = dn;  // dof = profundidad relativa (misma mascara)
      }
    }
    // PARA CLAUDE: oclusión ambiental por SSAO en CPU desde profundidad + normales guía (no hay un
    // término AO de escena que leer: el AO LabPBR ya va multiplicado en el albedo y en vanilla es 1).
    // Posiciones de vista reconstruidas con el fov; radio 0.75 bloques, 16 muestras deterministas en
    // anillo con radio en pantalla según profundidad, y blur 5x5 consciente de profundidad. Blanco =
    // sin oclusión, negro = ocluido; cielo = blanco. Es un pase de utilidad para post (multiplicar),
    // no entra en la suma de pases ni en la reconstrucción del look.
    {
      const float aspect = float(w) / float(std::max(h, 1u));
      auto viewPos = [&](uint32_t x, uint32_t y, float z) {
        const float nx = (2.0f * (float(x) + 0.5f) / float(w) - 1.0f) * aspect * tanHalf;
        const float ny = (1.0f - 2.0f * (float(y) + 0.5f) / float(h)) * tanHalf;
        return glm::vec3(nx * z, ny * z, z);  // z = profundidad en el eje de la cámara
      };
      std::vector<float> aoRaw(n, 1.0f);
      const float kRadius = 0.75f;  // bloques
      for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) {
          const size_t i = size_t(y) * w + x;
          const float z = d[i * 4];
          if (!(z > 0.0f && z < 1e8f)) continue;  // cielo
          const glm::vec3 p = viewPos(x, y, z);
          const glm::vec3 nw(nm[i * 4], nm[i * 4 + 1], nm[i * 4 + 2]);
          glm::vec3 nv(glm::dot(nw, cam.right), glm::dot(nw, cam.up), glm::dot(nw, cam.forward));
          const float nl = glm::length(nv);
          nv = nl > 1e-6f ? nv / nl : glm::vec3(0.0f, 0.0f, -1.0f);
          const float rPx = std::clamp(kRadius * focalPx / z, 2.0f, 48.0f);
          float occ = 0.0f;
          for (int k = 0; k < 16; ++k) {
            const float ang = float(k) * 2.399963f;  // ángulo áureo: anillo sin patrón
            const float rr = rPx * (0.35f + 0.65f * float(k % 4) / 3.0f);
            const int qx = std::clamp(int(std::lround(float(x) + std::cos(ang) * rr)), 0, int(w) - 1);
            const int qy = std::clamp(int(std::lround(float(y) + std::sin(ang) * rr)), 0, int(h) - 1);
            const float qz = d[(size_t(qy) * w + qx) * 4];
            if (!(qz > 0.0f && qz < 1e8f)) continue;
            const glm::vec3 v = viewPos(uint32_t(qx), uint32_t(qy), qz) - p;
            const float dist = glm::length(v);
            if (dist < 1e-4f || dist > kRadius) continue;
            const float facing = glm::dot(nv, v / dist);
            if (facing > 0.08f) occ += facing * (1.0f - dist / kRadius);
          }
          aoRaw[i] = std::clamp(1.0f - occ / 16.0f * 1.6f, 0.0f, 1.0f);
        }
      for (uint32_t y = 0; y < h; ++y)  // blur 5x5 sin cruzar saltos de profundidad
        for (uint32_t x = 0; x < w; ++x) {
          const size_t i = size_t(y) * w + x;
          const float z = d[i * 4];
          float sum = 0.0f, wsum = 0.0f;
          for (int dy = -2; dy <= 2; ++dy)
            for (int dx = -2; dx <= 2; ++dx) {
              const int qx = std::clamp(int(x) + dx, 0, int(w) - 1);
              const int qy = std::clamp(int(y) + dy, 0, int(h) - 1);
              const size_t q = size_t(qy) * w + qx;
              const float qz = d[q * 4];
              const float wgt = (z > 0.0f && z < 1e8f && qz > 0.0f && qz < 1e8f)
                                    ? 1.0f / (1.0f + 40.0f * std::fabs(qz - z) / z)
                                    : 1.0f;
              sum += aoRaw[q] * wgt;
              wsum += wgt;
            }
          const float ao = wsum > 0.0f ? sum / wsum : 1.0f;
          for (int c = 0; c < 3; ++c) util[5][i * 3 + c] = ao;
        }
    }
    const char* names[6] = {"dof", "Oclusión ambiental", "Profundidad", "Normal", "Color glossy", "Albedo"};
    const int order[6] = {4, 5, 3, 2, 1, 0};
    for (int k = 0; k < 6; ++k) {
      PsdLayer L;
      L.name = names[k];
      L.rgb = util[order[k]].data();
      L.visible = false;
      if (order[k] == 3 || order[k] == 4) L.alpha = depthAlpha.data();  // cielo transparente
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
  for (const PsdLayer& L : layers) {
    ExrLayer e;
    e.name = L.name;
    e.rgb = L.rgb;
    e.op = std::memcmp(L.blend, "lddg", 4) == 0 ? "add" : std::memcmp(L.blend, "fsub", 4) == 0 ? "subtract" : "normal";
    e.visible = L.visible;
    e.alpha = L.alpha;
    exl.push_back(e);
  }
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
  // Sidecars 16 bits dof/AO + datos del foco: el PSD es 32 bits y Lens Blur de Photoshop no
  // trabaja ahi; estos PNG llevan los valores exactos (cielo transparente en el dof).
  {
    std::string sideBase = psdPath;
    const std::string suffix = "_pases.psd";
    if (sideBase.size() > suffix.size() && sideBase.compare(sideBase.size() - suffix.size(), suffix.size(), suffix) == 0)
      sideBase.resize(sideBase.size() - suffix.size());
    if (!writePng16GrayAlpha(sideBase + "_dof.png", w, h, util[4].data(), depthAlpha.data(), error) ||
        !writePng16GrayAlpha(sideBase + "_ao.png", w, h, util[5].data(), nullptr, error))
      return false;
    const float range = dofZMax > dofZMin ? dofZMax - dofZMin : 1.0f;
    const float focusRel = std::clamp(1.0f - (dofFocus - dofZMin) / range, 0.0f, 1.0f);
    std::ofstream txt(u8path(sideBase + "_dof.txt"));
    txt << "mcrt dof: mascara de profundidad RELATIVA al cuadro (pases nitidos, blur en post)\n"
        << "blanco = pixel mas cercano, negro = pixel mas lejano, cielo = transparente\n"
        << "zMin (bloques): " << dofZMin << "\n"
        << "zMax (bloques): " << dofZMax << "\n"
        << "distancia de enfoque (bloques): " << dofFocus << "\n"
        << "valor de la mascara en el foco (0..1): " << focusRel << "\n"
        << "Blur Focal Distance en Photoshop (0..255): " << std::lround(focusRel * 255.0f) << "\n"
        << "radio de lente de la preview (bloques): " << cam.lensRadius << "\n"
        << "alto de la imagen (px): " << h << "\n";
  }
  return true;
}

}  // namespace mcrt
