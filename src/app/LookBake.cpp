#include "app/LookBake.h"

#include "app/ExrRead.h"
#include "app/LookLut.h"
#include "convert/Process.h"

#include <stb_image_write.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace mcrt {
namespace fs = std::filesystem;
namespace {

std::string xmlAttr(const std::string& tag, const std::string& name) {
  const std::string key = " " + name + "=\"";
  const size_t a = tag.find(key);
  if (a == std::string::npos) return {};
  const size_t b = tag.find('"', a + key.size());
  std::string v = tag.substr(a + key.size(), b - a - key.size());
  const std::pair<const char*, const char*> ents[] = {
      {"&quot;", "\""}, {"&apos;", "'"}, {"&lt;", "<"}, {"&gt;", ">"}, {"&amp;", "&"}};
  for (const auto& e : ents)
    for (size_t p; (p = v.find(e.first)) != std::string::npos;) v.replace(p, std::strlen(e.first), e.second);
  return v;
}

}  // namespace

bool compositeExr(const ExrImageData& exr, std::vector<float>& rgb, std::string& error) {
  const size_t n = size_t(exr.w) * exr.h;
  rgb.assign(n * 3, 0.0f);
  if (exr.kritaLayers.empty()) {
    const int r = exr.channel("R"), g = exr.channel("G"), b = exr.channel("B");
    if (r < 0 || g < 0 || b < 0) {
      error = "el EXR no tiene canales R, G y B (ni capas de Krita)";
      return false;
    }
    for (size_t i = 0; i < n; ++i)
      rgb[i * 3] = exr.chans[r][i], rgb[i * 3 + 1] = exr.chans[g][i], rgb[i * 3 + 2] = exr.chans[b][i];
    return true;
  }
  // Capas de Krita, de abajo arriba (el orden del XML)
  bool usedRoot = false;
  int drawn = 0;
  for (size_t at = 0; (at = exr.kritaLayers.find("<layer ", at)) != std::string::npos;) {
    const size_t end = exr.kritaLayers.find('>', at);
    const std::string tag = exr.kritaLayers.substr(at, end - at);
    at = end;
    const std::string name = xmlAttr(tag, "name"), type = xmlAttr(tag, "nodetype");
    if (xmlAttr(tag, "visible") == "0") continue;
    if (!type.empty() && type != "paintlayer") {
      error = "la capa \"" + name + "\" es de tipo " + type + ": aplánala o conviértela en capa de pintura en Krita";
      return false;
    }
    std::string pre = xmlAttr(tag, "exr_name");
    if (pre.empty()) pre = name;
    int c[4] = {exr.channel(pre + ".R"), exr.channel(pre + ".G"), exr.channel(pre + ".B"), exr.channel(pre + ".A")};
    if (c[0] < 0 && !usedRoot) {  // Krita guarda una capa con los canales sin prefijo
      c[0] = exr.channel("R"), c[1] = exr.channel("G"), c[2] = exr.channel("B"), c[3] = exr.channel("A");
      usedRoot = true;
    }
    if (c[0] < 0 || c[1] < 0 || c[2] < 0) {
      error = "no encuentro los canales de la capa \"" + name + "\"";
      return false;
    }
    const std::string op = xmlAttr(tag, "compositeop");
    const std::string opac = xmlAttr(tag, "opacity");
    const float o = opac.empty() ? 1.0f : std::clamp(float(std::atof(opac.c_str())) / 255.0f, 0.0f, 1.0f);
    if (op != "normal" && op != "add" && op != "subtract") {
      error = "la capa \"" + name + "\" usa el modo \"" + op + "\": solo sé hornear normal, añadir y restar";
      return false;
    }
    for (size_t i = 0; i < n; ++i) {
      const float a = c[3] >= 0 ? exr.chans[c[3]][i] : 1.0f;
      for (int k = 0; k < 3; ++k) {
        float& d = rgb[i * 3 + k];
        const float s = exr.chans[c[k]][i] * o;  // EXR: color premultiplicado por el alfa
        if (op == "add") d += s;
        else if (op == "subtract") d -= s;
        else d = s + d * (1.0f - a * o);
      }
    }
    ++drawn;
  }
  if (drawn == 0) {
    error = "no hay ninguna capa visible";
    return false;
  }
  return true;
}

bool findLookCube(const std::string& exrPath, std::string& cubePath, std::string& error) {
  std::error_code ec;
  const fs::path p = fs::absolute(u8path(exrPath), ec);
  const std::string stem = pathToUtf8(p.stem());
  std::vector<fs::path> cubes;
  for (const auto& e : fs::directory_iterator(p.parent_path(), ec)) {
    const std::string fn = pathToUtf8(e.path().filename());
    if (fn.size() > 10 && fn.compare(fn.size() - 10, 10, "_look.cube") == 0) cubes.push_back(e.path());
  }
  size_t best = 0;
  for (const fs::path& c : cubes) {
    const std::string fn = pathToUtf8(c.filename());
    const std::string base = fn.substr(0, fn.size() - 10);
    if (stem.rfind(base, 0) == 0 && base.size() > best) {
      best = base.size();
      cubePath = pathToUtf8(c);
    }
  }
  if (best > 0) return true;
  if (cubes.size() == 1) {
    cubePath = pathToUtf8(cubes[0]);
    return true;
  }
  error = cubes.empty() ? "no hay ningún *_look.cube de mcrt en la carpeta del EXR (exporta con pases para tenerlo)"
                        : "hay varios *_look.cube en la carpeta y ninguno coincide con el nombre del EXR; deja el "
                          "nombre del EXR empezando como el del .cube";
  return false;
}

std::string bakedPngPath(const std::string& exrPath) {
  std::error_code ec;
  fs::path p = fs::absolute(u8path(exrPath), ec);
  return pathToUtf8(p.parent_path() / u8path(pathToUtf8(p.stem()) + "_look.png"));
}

bool bakeLookPng(const std::string& exrPath, const std::string& lookPath, const std::string& pngPath,
                 std::string& message, std::string& error) {
  std::string cube = lookPath;
  if (cube.empty() && !findLookCube(exrPath, cube, error)) return false;
  std::vector<float> lut;
  gpu::PostParams pp{};
  bool exact = false;
  if (!readLookCube(cube, lut, pp, exact, error)) return false;
  ExrImageData exr;
  if (!readExr(exrPath, exr, error)) return false;
  std::vector<float> rgb;
  if (!compositeExr(exr, rgb, error)) return false;
  const size_t n = size_t(exr.w) * exr.h;
  const float ex = std::exp2(pp.exposure);
  std::vector<uint8_t> px(n * 3);
  for (size_t i = 0; i < n; ++i) {
    const glm::vec3 c(rgb[i * 3], rgb[i * 3 + 1], rgb[i * 3 + 2]);
    const glm::vec3 o = exact ? postLook(pp, c * ex) : applyLookLut(lut, c);
    for (int k = 0; k < 3; ++k) px[i * 3 + k] = uint8_t(std::lround(std::clamp(o[k], 0.0f, 1.0f) * 255.0f));
  }
  std::vector<uint8_t> png;
  stbi_write_png_to_func(
      [](void* ctx, void* data, int size) {
        auto* v = static_cast<std::vector<uint8_t>*>(ctx);
        v->insert(v->end(), static_cast<uint8_t*>(data), static_cast<uint8_t*>(data) + size);
      },
      &png, int(exr.w), int(exr.h), 3, px.data(), int(exr.w) * 3);
  std::ofstream f(u8path(pngPath), std::ios::binary);
  if (png.empty() || !f.write(reinterpret_cast<const char*>(png.data()), std::streamsize(png.size()))) {
    error = "no se pudo escribir " + pngPath;
    return false;
  }
  message = "PNG con el look de mcrt: " + pngPath + " (" + std::to_string(exr.w) + "x" + std::to_string(exr.h) +
            ", look de " + pathToUtf8(u8path(cube).filename()) +
            (exact ? ", exacto" : ", por el LUT: sin los parámetros de mcrt, error de interpolación") + ")";
  return true;
}

}  // namespace mcrt
