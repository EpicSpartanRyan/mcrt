#include "app/LookLut.h"

#include "convert/Process.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>

namespace mcrt {
namespace {
using glm::vec3;

// ---- Copia literal de post.comp (mismas constantes; glm::mat3 es por columnas como GLSL) ----
vec3 acesFitted(vec3 x) {
  const float a = 2.51f, b = 0.03f, c = 2.43f, d = 0.59f, e = 0.14f;
  return glm::clamp((x * (a * x + b)) / (x * (c * x + d) + e), 0.0f, 1.0f);
}
float lottes(float x, float peak, float shoulder, float contrast) {
  const float midIn = 0.18f, midOut = 0.18f;
  float a = contrast, d = shoulder;
  float hdrMax = std::max(peak, 1.0001f);
  float ad = a * d;
  float midInA = std::pow(midIn, a), midInAD = std::pow(midIn, ad);
  float hdrMaxA = std::pow(hdrMax, a), hdrMaxAD = std::pow(hdrMax, ad);
  float b = (-midInA + hdrMaxA * midOut) / ((hdrMaxAD - midInAD) * midOut);
  float c = (hdrMaxAD * midInA - hdrMaxA * midInAD * midOut) / ((hdrMaxAD - midInAD) * midOut);
  float xa = std::pow(std::max(x, 0.0f), a);
  return glm::clamp(xa / (std::pow(xa, d) * b + c), 0.0f, 1.0f);
}
vec3 agxContrast(vec3 x) {
  vec3 x2 = x * x, x4 = x2 * x2;
  return 15.5f * x4 * x2 - 40.14f * x4 * x + 31.96f * x4 - 6.868f * x2 * x + 0.4298f * x2 + 0.1191f * x - 0.00232f;
}
vec3 agxPunchy(vec3 c) {
  const glm::mat3 inset(0.842479062253094f, 0.0423282422610123f, 0.0423756549057051f, 0.0784335999999992f,
                        0.878468636469772f, 0.0784336f, 0.0792237451477643f, 0.0791661274605434f, 0.879142973793104f);
  const glm::mat3 outset(1.19687900512017f, -0.0528968517574562f, -0.0529716355144438f, -0.0980208811401368f,
                         1.15190312990417f, -0.0980434501171241f, -0.0990297440797205f, -0.0989611768448433f,
                         1.15107367264116f);
  const float minEv = -12.47393f, maxEv = 4.026069f;
  vec3 v = inset * c;
  v = (glm::clamp(glm::log2(glm::max(v, vec3(1e-10f))), minEv, maxEv) - minEv) / (maxEv - minEv);
  v = glm::clamp(agxContrast(v), 0.0f, 1.0f);
  float luma = glm::dot(v, vec3(0.2126f, 0.7152f, 0.0722f));
  v = glm::pow(v, vec3(1.35f));
  v = luma + 1.4f * (v - luma);
  v = outset * glm::max(v, vec3(0.0f));
  return glm::clamp(glm::pow(glm::max(v, vec3(0.0f)), vec3(2.2f)), 0.0f, 1.0f);
}
float aces2Tonescale(float x) {
  const float g = 1.15f, t1 = 0.04f, m2 = 1.04710f, s2 = 0.91986f;
  float f = m2 * std::pow(std::max(x, 0.0f) / (x + s2), g);
  return std::max(0.0f, f * f / (f + t1));
}
vec3 linToOklab(vec3 c) {
  vec3 lms(glm::dot(c, vec3(0.4122214708f, 0.5363325363f, 0.0514459929f)),
           glm::dot(c, vec3(0.2119034982f, 0.6806995451f, 0.1073969566f)),
           glm::dot(c, vec3(0.0883024619f, 0.2817188376f, 0.6299787005f)));
  lms = glm::sign(lms) * glm::pow(glm::abs(lms), vec3(1.0f / 3.0f));
  return vec3(glm::dot(lms, vec3(0.2104542553f, 0.7936177850f, -0.0040720468f)),
              glm::dot(lms, vec3(1.9779984951f, -2.4285922050f, 0.4505937099f)),
              glm::dot(lms, vec3(0.0259040371f, 0.7827717662f, -0.8086757660f)));
}
vec3 oklabToLin(vec3 c) {
  vec3 lms(c.x + 0.3963377774f * c.y + 0.2158037573f * c.z, c.x - 0.1055613458f * c.y - 0.0638541728f * c.z,
           c.x - 0.0894841775f * c.y - 1.2914855480f * c.z);
  lms = lms * lms * lms;
  return vec3(glm::dot(lms, vec3(4.0767416621f, -3.3077115913f, 0.2309699292f)),
              glm::dot(lms, vec3(-1.2684380046f, 2.6097574011f, -0.3413193965f)),
              glm::dot(lms, vec3(-0.0041960863f, -0.7034186147f, 1.7076147010f)));
}
bool inGamut(vec3 c) {
  return glm::all(glm::greaterThanEqual(c, vec3(-1e-4f))) && glm::all(glm::lessThanEqual(c, vec3(1.0f + 1e-4f)));
}
vec3 aces2(vec3 c) {
  float Y = glm::dot(c, vec3(0.2126f, 0.7152f, 0.0722f));
  if (Y <= 1e-8f) return vec3(0.0f);
  vec3 lab = linToOklab(c);
  float Lt = std::pow(aces2Tonescale(Y), 1.0f / 3.0f);
  glm::vec2 ab = glm::vec2(lab.y, lab.z) * (Lt / std::max(lab.x, 1e-6f));
  vec3 o(Lt, ab);
  if (inGamut(oklabToLin(o))) return glm::clamp(oklabToLin(o), 0.0f, 1.0f);
  float Lf = std::min(Lt, 0.3f), lo = 0.0f, hi = 1.0f;
  for (int i = 0; i < 12; ++i) {
    float s = 0.5f * (lo + hi);
    if (inGamut(oklabToLin(vec3(glm::mix(Lt, Lf, s), ab * (1.0f - s))))) hi = s;
    else lo = s;
  }
  return glm::clamp(oklabToLin(vec3(glm::mix(Lt, Lf, hi), ab * (1.0f - hi))), 0.0f, 1.0f);
}
vec3 tonemap(const gpu::PostParams& pp, vec3 c) {
  if (pp.tonemapper == 1u) return acesFitted(c);
  if (pp.tonemapper == 2u) {
    float m = std::max(c.r, std::max(c.g, c.b));
    if (m <= 1e-6f) return vec3(0.0f);
    return c * (lottes(m, pp.hdrPeak, pp.hdrShoulder, pp.hdrContrast) / m);
  }
  if (pp.tonemapper == 4u) return agxPunchy(c);
  if (pp.tonemapper == 5u) return aces2(c);
  if (pp.tonemapper == 3u) {
    float w2 = pp.hdrPeak * pp.hdrPeak;
    return glm::clamp(c * (1.0f + c / w2) / (1.0f + c), 0.0f, 1.0f);
  }
  return glm::clamp(c, 0.0f, 1.0f);
}

float lutCoord(float v) {  // luz lineal -> posición 0..1 en el LUT
  const float l = std::log2(std::max(v, 1e-30f));
  return glm::clamp((l - kLookLog2Min) / (kLookLog2Max - kLookLog2Min), 0.0f, 1.0f);
}

}  // namespace

glm::vec3 postLook(const gpu::PostParams& pp, glm::vec3 c) {
  c = tonemap(pp, glm::max(c, vec3(0.0f)));
  if (pp.warmth > 0.0f) {
    const vec3 shadowTint(1.531f, 0.819f, 1.237f), lightTint(1.631f, 0.848f, 0.656f);
    float l = std::pow(glm::dot(c, vec3(0.2126f, 0.7152f, 0.0722f)), 1.0f / 2.2f);
    vec3 tint = glm::mix(shadowTint, lightTint, glm::smoothstep(0.15f, 0.75f, l));
    c = glm::clamp(c * glm::max(glm::mix(vec3(1.0f), tint, pp.warmth), vec3(0.0f)), 0.0f, 1.0f);
  }
  vec3 g = glm::pow(c, vec3(1.0f / 2.2f));
  g = (g - 0.5f) * pp.contrast + 0.5f;
  float luma = glm::dot(g, vec3(0.2126f, 0.7152f, 0.0722f));
  g = glm::mix(vec3(luma), g, pp.saturation);
  float sat = std::max(g.r, std::max(g.g, g.b)) - std::min(g.r, std::min(g.g, g.b));
  g = glm::mix(vec3(luma), g, 1.0f + pp.vibrance * (1.0f - glm::clamp(sat, 0.0f, 1.0f)));
  g = glm::clamp(g, 0.0f, 1.0f);
  vec3 lin = glm::pow(g, vec3(2.2f));
  return glm::pow(lin, vec3(1.0f / std::max(pp.gamma, 0.1f)));
}

std::vector<float> buildLookLut(const gpu::PostParams& pp) {
  const int n = kLookCubeSize;
  const float ex = std::exp2(pp.exposure);
  std::vector<float> lut(size_t(n) * n * n * 3);
  auto lin = [&](int i) {
    return std::exp2(kLookLog2Min + (kLookLog2Max - kLookLog2Min) * float(i) / float(n - 1));
  };
  for (int b = 0; b < n; ++b)
    for (int g = 0; g < n; ++g)
      for (int r = 0; r < n; ++r) {  // orden .cube: rojo el que más rápido cambia
        const vec3 o = postLook(pp, vec3(lin(r), lin(g), lin(b)) * ex);
        float* d = &lut[((size_t(b) * n + g) * n + r) * 3];
        d[0] = o.r, d[1] = o.g, d[2] = o.b;
      }
  return lut;
}

glm::vec3 applyLookLut(const std::vector<float>& lut, glm::vec3 v) {
  int n = 2;
  while (size_t(n + 1) * (n + 1) * (n + 1) * 3 <= lut.size()) ++n;
  float p[3] = {lutCoord(v.r) * (n - 1), lutCoord(v.g) * (n - 1), lutCoord(v.b) * (n - 1)};
  int i0[3];
  float f[3];
  for (int k = 0; k < 3; ++k) {
    i0[k] = std::min(int(p[k]), n - 2);
    f[k] = p[k] - float(i0[k]);
  }
  vec3 out(0.0f);
  for (int c = 0; c < 8; ++c) {
    const int r = i0[0] + (c & 1), g = i0[1] + ((c >> 1) & 1), b = i0[2] + ((c >> 2) & 1);
    const float w = ((c & 1) ? f[0] : 1 - f[0]) * (((c >> 1) & 1) ? f[1] : 1 - f[1]) * (((c >> 2) & 1) ? f[2] : 1 - f[2]);
    const float* d = &lut[((size_t(b) * n + g) * n + r) * 3];
    out += w * vec3(d[0], d[1], d[2]);
  }
  return out;
}

bool writeLookCube(const std::string& path, const std::vector<float>& lut, const gpu::PostParams& pp,
                   std::string& error) {
  std::ofstream f(u8path(path), std::ios::binary);
  if (!f) {
    error = "no se pudo escribir " + path;
    return false;
  }
  char buf[96];
  f << "TITLE \"mcrt look\"\n# Entrada: luz lineal codificada en log2, de 2^" << kLookLog2Min << " a 2^"
    << kLookLog2Max << " (usar con el .ocio de al lado)\n";
  std::snprintf(buf, sizeof(buf), "# mcrt-post %u %.9g %.9g %.9g %.9g", pp.tonemapper, pp.exposure, pp.contrast,
                pp.saturation, pp.vibrance);
  f << buf;
  std::snprintf(buf, sizeof(buf), " %.9g %.9g %.9g %.9g %.9g\n", pp.gamma, pp.hdrPeak, pp.hdrShoulder, pp.hdrContrast,
                pp.warmth);
  f << buf;
  f << "LUT_3D_SIZE " << kLookCubeSize << "\n";
  for (size_t i = 0; i < lut.size(); i += 3) {
    std::snprintf(buf, sizeof(buf), "%.6f %.6f %.6f\n", lut[i], lut[i + 1], lut[i + 2]);
    f << buf;
  }
  return bool(f);
}

bool readLookCube(const std::string& path, std::vector<float>& lut, gpu::PostParams& pp, bool& hasPost,
                  std::string& error) {
  std::ifstream f(u8path(path));
  if (!f) {
    error = "no se pudo abrir " + path;
    return false;
  }
  hasPost = false;
  lut.clear();
  int size = 0;
  std::string line;
  while (std::getline(f, line)) {
    if (line.rfind("# mcrt-post ", 0) == 0) {
      gpu::PostParams p{};
      if (std::sscanf(line.c_str() + 12, "%u %f %f %f %f %f %f %f %f %f", &p.tonemapper, &p.exposure, &p.contrast,
                      &p.saturation, &p.vibrance, &p.gamma, &p.hdrPeak, &p.hdrShoulder, &p.hdrContrast,
                      &p.warmth) == 10) {
        pp = p;
        hasPost = true;
      }
      continue;
    }
    if (line.empty() || line[0] == '#' || line.rfind("TITLE", 0) == 0 || line.rfind("DOMAIN", 0) == 0) continue;
    if (line.rfind("LUT_3D_SIZE", 0) == 0) {
      size = std::atoi(line.c_str() + 11);
      continue;
    }
    if (line.rfind("LUT_1D_SIZE", 0) == 0) {
      error = "LUT 1D: hace falta un LUT 3D";
      return false;
    }
    float r, g, b;
    if (std::sscanf(line.c_str(), "%f %f %f", &r, &g, &b) == 3) lut.insert(lut.end(), {r, g, b});
  }
  if (size < 2 || lut.size() != size_t(size) * size * size * 3) {
    error = "el .cube no tiene un LUT 3D completo";
    return false;
  }
  return true;
}

bool writeLookOcio(const std::string& path, const std::string& cubeFileName, std::string& error) {
  std::ofstream f(u8path(path), std::ios::binary);
  if (!f) {
    error = "no se pudo escribir " + path;
    return false;
  }
  const std::string vars = "[" + std::to_string(int(kLookLog2Min)) + ", " + std::to_string(int(kLookLog2Max)) + "]";
  f << "ocio_profile_version: 1\n"
       "description: mcrt look (exposicion, tonemapper y grading del PNG) para los pases lineales\n"
       "search_path: \".\"\n"
       "strictparsing: true\n"
       "luma: [0.2126, 0.7152, 0.0722]\n"
       "roles:\n"
       "  default: linear\n"
       "  reference: linear\n"
       "  scene_linear: linear\n"
       "  data: raw\n"
       "  color_picking: mcrt\n"
       "  compositing_log: linear\n"
       "  color_timing: linear\n"
       "  texture_paint: linear\n"
       "  matte_paint: linear\n"
       "displays:\n"
       "  mcrt:\n"
       "    - !<View> {name: mcrt, colorspace: mcrt}\n"
       "    - !<View> {name: Raw, colorspace: raw}\n"
       "active_displays: [mcrt]\n"
       "active_views: [mcrt, Raw]\n"
       "colorspaces:\n"
       "  - !<ColorSpace>\n"
       "    name: linear\n"
       "    family: \"\"\n"
       "    bitdepth: 32f\n"
       "    isdata: false\n"
       "    allocation: lg2\n"
       "    allocationvars: " << vars << "\n"
       "  - !<ColorSpace>\n"
       "    name: raw\n"
       "    family: \"\"\n"
       "    bitdepth: 32f\n"
       "    isdata: true\n"
       "  - !<ColorSpace>\n"
       "    name: mcrt\n"
       "    family: \"\"\n"
       "    bitdepth: 32f\n"
       "    isdata: false\n"
       "    from_reference: !<GroupTransform>\n"
       "      children:\n"
       "        - !<AllocationTransform> {allocation: lg2, vars: " << vars << "}\n"
       "        - !<FileTransform> {src: \"" << cubeFileName << "\", interpolation: linear}\n";
  return bool(f);
}

}  // namespace mcrt
