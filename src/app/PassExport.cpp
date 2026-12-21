#include "app/PassExport.h"

#include "app/ExrWriter.h"
#include "app/LookLut.h"
#include "app/PsdWriter.h"
#include "convert/Process.h"
#include "renderer/ImageExport.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <thread>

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
                     const PassCamera& cam, const std::string& psdPath, const std::string& exrPath,
                     PassCheck& check, std::string& error, std::vector<float>* finalDofRgba) {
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
  std::vector<float> depthAlpha, dofAlpha, depthZ;
  std::string dofInfo;
  float dofFocus = 20.0f, dofFocalPx = 1.0f;
  {  // Utilidades (ocultas): albedo, color glossy, normal, profundidad, dof, oclusión ambiental
    std::vector<float> a, s, nm, d;
    readImageFloat4(ctx, t.albedo, a);
    readImageFloat4(ctx, t.specAlbedo, s);
    readImageFloat4(ctx, t.normal, nm);
    readImageFloat4(ctx, t.depth, d);
    // PARA CLAUDE (2026-12-21, Bryan, dao2): el mapeo lineal relativo era inutil: zMin 8.88,
    // zMax 9587 (horizonte), foco 12.38 -> mascara en el foco 0.9996, todo blanco. Ahora el mapeo
    // es en PROFUNDIDAD INVERSA (dioptrias, 1/z), que es como crece el circulo de confusion, con
    // rango robusto por percentiles (0.5/99.5 de los hits) para que el horizonte no aplaste nada:
    //  - "dof" RGB: firmado y centrado en el foco (foco = 0.5 exacto, cerca -> blanco, lejos ->
    //    negro), cada lado normalizado por su distancia dioptrica al percentil. Con dao2: 8.88->1,
    //    12.38->0.5, 20->0.31, 100->0.06, infinito->0. Sirve tal cual como mapa de Lens Blur
    //    (Photoshop: Blur Focal Distance 128; el radio es el slider de ratio).
    //  - "dof" ALFA: cantidad de blur 0..1 (0 en el foco, 1 en el CoC maximo del cuadro, cielo=1).
    //    Krita NO tiene Lens Blur con mapa de profundidad (su Lens Blur es uniforme), asi que el
    //    flujo Krita es: clonar la capa reconstruida, Lens Blur al clon con el radio maximo, mascara
    //    de transparencia al clon y pegar ahi el alfa de "dof" (seleccion desde el alfa de la capa
    //    dof -> rellenar la mascara); el slider es la opacidad/radio del clon. Por eso el alfa dof
    //    ya NO es "cielo transparente": es la mascara de blur lista para usar.
    //  - "Profundidad": inversa relativa (cerca blanco, lejos negro, cielo transparente alfa 0).
    // Sin sidecars PNG/TXT (Bryan: solo dentro del EXR/PSD); los datos del foco van en el atributo
    // de cabecera EXR "mcrt_dof". Todos los pases NITIDOS (export estenopeica); el PNG final lleva
    // el DOF compuesto abajo desde este mismo CoC, como la preview.
    const float focus = cam.focusDistance > 0.01f ? cam.focusDistance : 20.0f;
    const float tanHalf = std::tan(glm::radians(std::clamp(cam.fovY, 1.0f, 179.0f)) * 0.5f);
    const float focalPx = 0.5f * float(h) / std::max(tanHalf, 1e-4f);
    dofFocus = focus;
    dofFocalPx = focalPx;
    std::vector<float> zs;
    zs.reserve(n / 16 + 1);
    for (size_t i = 0; i < n; i += 7)
      if (d[i * 4] > 0.0f && d[i * 4] < 1e8f) zs.push_back(d[i * 4]);
    std::sort(zs.begin(), zs.end());
    auto pct = [&](float q) { return zs.empty() ? focus : zs[size_t(q * float(zs.size() - 1))]; };
    const float zNear = std::min(pct(0.005f), focus);
    const float zFar = std::max(pct(0.995f), focus);
    const float invF = 1.0f / focus;
    const float nearSpan = std::max(1.0f / std::max(zNear, 1e-3f) - invF, 0.25f * invF);
    const float farSpan = std::max(invF - 1.0f / std::max(zFar, focus), 0.25f * invF);
    auto cocPx = [&](float z) {  // diametro del circulo de confusion, misma formula que las guias
      if (cam.lensRadius <= 0.0f) return 0.0f;
      const float rel = z > 0.0f && z < 1e8f ? std::fabs(z - focus) / z : 1.0f;  // cielo: infinito
      return 2.0f * cam.lensRadius * rel / focus * focalPx;
    };
    const float cocMax = std::max(cocPx(zNear), cocPx(1e9f));
    depthAlpha.assign(n, 0.0f);
    dofAlpha.assign(n, 0.0f);
    depthZ.assign(n, 0.0f);
    for (size_t i = 0; i < n; ++i) {
      const float dv = d[i * 4];
      const bool hit = dv > 0.0f && dv < 1e8f;
      depthZ[i] = hit ? dv : 0.0f;
      const float inv = hit ? 1.0f / dv : 0.0f;
      const float dn = hit ? std::clamp((inv - 1.0f / zFar) / std::max(1.0f / zNear - 1.0f / zFar, 1e-6f), 0.0f, 1.0f) : 0.0f;
      const float dd = inv >= invF ? 0.5f + 0.5f * std::min((inv - invF) / nearSpan, 1.0f)
                                   : 0.5f - 0.5f * std::min((invF - inv) / farSpan, 1.0f);
      depthAlpha[i] = hit ? 1.0f : 0.0f;  // cielo transparente en Profundidad
      dofAlpha[i] = cocMax > 0.0f ? std::clamp(cocPx(dv) / cocMax, 0.0f, 1.0f) : 0.0f;  // mascara de blur
      for (int c = 0; c < 3; ++c) {
        util[0][i * 3 + c] = a[i * 4 + c];
        util[1][i * 3 + c] = s[i * 4 + c];
        util[2][i * 3 + c] = 0.5f + 0.5f * nm[i * 4 + c];
        util[3][i * 3 + c] = dn;
        util[4][i * 3 + c] = dd;
      }
    }
    char info[512];
    std::snprintf(info, sizeof(info),
                  "mcrt dof: RGB firmado centrado en el foco (foco=0.5, cerca blanco, lejos negro, "
                  "profundidad inversa, percentiles 0.5/99.5); alfa = cantidad de blur 0..1 para mascara "
                  "en Krita; foco=%.4g bloques, zNear=%.4g, zFar=%.4g, radioLente=%.4g bloques, "
                  "cocMax=%.4g px, alto=%u px; Photoshop Lens Blur: Blur Focal Distance 128, radio = slider",
                  focus, zNear, zFar, cam.lensRadius, cocMax, h);
    dofInfo = info;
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
      if (order[k] == 3) L.alpha = depthAlpha.data();       // Profundidad: cielo transparente
      if (order[k] == 4) L.alpha = dofAlpha.data();         // dof: alfa = cantidad de blur (Krita)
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

  // PARA CLAUDE (2026-12-21, Bryan): el PNG final SI lleva DOF como la preview, pero los pases
  // salen nitidos. Sin segundo trace: compuesto en CPU sobre el lineal (antes del tonemap, como la
  // lente) con piramide de promedios 2x2 y radio = CoC/2 por pixel (misma formula que las guias).
  // Es gather por niveles, no bokeh fisico: en oclusiones primer plano/fondo puede sangrar un poco,
  // pero el ratio y el foco son los de la preview y cuesta O(n log n) en vez de duplicar el render.
  std::vector<float> finalDof;
  if (cam.lensRadius > 0.0f) {
    struct Level { uint32_t w, h; std::vector<float> rgb; };
    std::vector<Level> pyr;
    pyr.push_back({w, h, composite});
    while (pyr.back().w > 1 || pyr.back().h > 1) {
      const Level& s0 = pyr.back();
      Level lv{std::max(1u, (s0.w + 1) / 2), std::max(1u, (s0.h + 1) / 2), {}};
      lv.rgb.assign(size_t(lv.w) * lv.h * 3, 0.0f);
      for (uint32_t y = 0; y < lv.h; ++y)
        for (uint32_t x = 0; x < lv.w; ++x) {
          float acc[3] = {0, 0, 0};
          int cnt = 0;
          for (int dy = 0; dy < 2; ++dy)
            for (int dx = 0; dx < 2; ++dx) {
              const uint32_t qx = std::min(2 * x + dx, s0.w - 1), qy = std::min(2 * y + dy, s0.h - 1);
              for (int c = 0; c < 3; ++c) acc[c] += s0.rgb[(size_t(qy) * s0.w + qx) * 3 + c];
              ++cnt;
            }
          for (int c = 0; c < 3; ++c) lv.rgb[(size_t(y) * lv.w + x) * 3 + c] = acc[c] / float(cnt);
        }
      pyr.push_back(std::move(lv));
      if (pyr.size() > 12) break;
    }
    auto sample = [&](int li, float fx, float fy, float* out) {
      const Level& lv = pyr[size_t(std::clamp(li, 0, int(pyr.size()) - 1))];
      const float sx = std::clamp(fx * float(lv.w) - 0.5f, 0.0f, float(lv.w - 1));
      const float sy = std::clamp(fy * float(lv.h) - 0.5f, 0.0f, float(lv.h - 1));
      const uint32_t x0 = uint32_t(sx), y0 = uint32_t(sy);
      const uint32_t x1 = std::min(x0 + 1, lv.w - 1), y1 = std::min(y0 + 1, lv.h - 1);
      const float ax = sx - float(x0), ay = sy - float(y0);
      for (int c = 0; c < 3; ++c) {
        auto at = [&](uint32_t xx, uint32_t yy) { return lv.rgb[(size_t(yy) * lv.w + xx) * 3 + c]; };
        out[c] = (at(x0, y0) * (1 - ax) + at(x1, y0) * ax) * (1 - ay) +
                 (at(x0, y1) * (1 - ax) + at(x1, y1) * ax) * ay;
      }
    };
    finalDof.assign(n * 4, 1.0f);
    const float ex2 = std::exp2(pp.exposure);
    auto rows = [&](uint32_t y0, uint32_t y1) {
      for (uint32_t y = y0; y < y1; ++y)
        for (uint32_t x = 0; x < w; ++x) {
          const size_t i = size_t(y) * w + x;
          const float z = depthZ[i];
          const float rel = z > 0.0f ? std::fabs(z - dofFocus) / z : 1.0f;
          const float radius = cam.lensRadius * rel / dofFocus * dofFocalPx;  // CoC/2 en px
          glm::vec3 c(composite[i * 3], composite[i * 3 + 1], composite[i * 3 + 2]);
          if (radius > 0.5f) {
            const float level = std::clamp(std::log2(radius), 0.0f, float(pyr.size() - 1));
            const int l0 = int(level);
            float a3[3], b3[3];
            sample(l0, (float(x) + 0.5f) / float(w), (float(y) + 0.5f) / float(h), a3);
            sample(l0 + 1, (float(x) + 0.5f) / float(w), (float(y) + 0.5f) / float(h), b3);
            const float t = level - float(l0);
            const float mixK = std::clamp((radius - 0.5f) / 1.5f, 0.0f, 1.0f);
            for (int ch = 0; ch < 3; ++ch)
              c[ch] = glm::mix(c[ch], glm::mix(a3[ch], b3[ch], t), mixK);
          }
          const glm::vec3 o = postLook(pp, c * ex2);
          finalDof[i * 4] = o.x, finalDof[i * 4 + 1] = o.y, finalDof[i * 4 + 2] = o.z;
        }
    };
    const unsigned workers = std::max(1u, std::thread::hardware_concurrency());
    std::vector<std::thread> pool;
    for (unsigned tI = 0; tI < workers; ++tI)
      pool.emplace_back(rows, h * tI / workers, h * (tI + 1) / workers);
    for (auto& th : pool) th.join();
    if (finalDofRgba) *finalDofRgba = finalDof;
  }

  // Arriba, oculta, la imagen final del PNG pasada a lineal: al abrir se ve la reconstruida, sin tocar nada
  std::vector<uint8_t> ldr;
  readImageRgba(ctx, t.ldr, ldr);
  std::vector<float> fin(n * 3);
  for (size_t i = 0; i < n; ++i)
    for (int c = 0; c < 3; ++c) {
      const float v = finalDof.empty() ? ldr[i * 4 + c] / 255.0f : finalDof[i * 4 + c];
      fin[i * 3 + c] = v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
    }
  PsdLayer top;
  top.name = "Final mcrt";
  top.rgb = fin.data();
  top.visible = false;
  layers.push_back(top);

  // Look (LUT): la reconstrucción con el LUT debe dar el PNG (con DOF, el PNG va desenfocado y esta
  // comparación mide nitido-vs-desenfocado: no es error del look). Se mide el port exacto y el LUT interpolado.
  const std::vector<float> lut = buildLookLut(pp);
  double sumExact = 0.0, sumLut = 0.0;
  for (size_t i = 0; i < n; ++i) {
    const glm::vec3 c(composite[i * 3], composite[i * 3 + 1], composite[i * 3 + 2]);
    const glm::vec3 png = finalDof.empty()
                              ? glm::vec3(ldr[i * 4] / 255.0f, ldr[i * 4 + 1] / 255.0f, ldr[i * 4 + 2] / 255.0f)
                              : glm::vec3(finalDof[i * 4], finalDof[i * 4 + 1], finalDof[i * 4 + 2]);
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
  if (!writeExrLayers(exrPath, w, h, exl, error, dofInfo)) {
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
