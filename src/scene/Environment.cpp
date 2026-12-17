#include "scene/Environment.h"

#include "convert/Process.h"

#include <stb_image.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>

namespace mcrt {

bool loadEnvironmentHdr(const std::string& path, EnvironmentData& out, std::string& error) {
  // Lectura vía memoria: stbi_loadf con FILE* no acepta rutas UTF-8 en Windows
  std::ifstream f(u8path(path), std::ios::binary | std::ios::ate);
  if (!f) {
    error = "No se puede abrir " + path;
    return false;
  }
  std::vector<unsigned char> bytes(size_t(f.tellg()));
  f.seekg(0);
  f.read(reinterpret_cast<char*>(bytes.data()), std::streamsize(bytes.size()));
  int w = 0, h = 0, comp = 0;
  float* px = stbi_loadf_from_memory(bytes.data(), int(bytes.size()), &w, &h, &comp, 3);
  if (!px) {
    error = std::string("HDRI ilegible (") + (stbi_failure_reason() ? stbi_failure_reason() : "?") + "): " + path;
    return false;
  }
  out = EnvironmentData{};
  out.path = path;
  out.width = uint32_t(w);
  out.height = uint32_t(h);
  out.rgba.resize(size_t(w) * size_t(h) * 4);
  for (size_t i = 0; i < size_t(w) * size_t(h); ++i) {
    for (int c = 0; c < 3; ++c) {
      float v = px[i * 3 + c];
      out.rgba[i * 4 + c] = std::isfinite(v) ? std::max(v, 0.0f) : 0.0f;
    }
    out.rgba[i * 4 + 3] = 1.0f;
  }
  stbi_image_free(px);

  // Distribución a resolución reducida (máx. 1024x512): promedio por bloques
  const uint32_t dw = std::min<uint32_t>(out.width, 1024), dh = std::min<uint32_t>(out.height, 512);
  out.distW = dw;
  out.distH = dh;
  std::vector<double> func(size_t(dw) * dh, 0.0);
  const double pi = 3.14159265358979323846;
  for (uint32_t y = 0; y < dh; ++y) {
    uint32_t y0 = y * out.height / dh, y1 = std::max(y0 + 1, (y + 1) * out.height / dh);
    double sinTheta = std::sin(pi * (y + 0.5) / dh);
    for (uint32_t x = 0; x < dw; ++x) {
      uint32_t x0 = x * out.width / dw, x1 = std::max(x0 + 1, (x + 1) * out.width / dw);
      double sum = 0.0;
      for (uint32_t yy = y0; yy < y1; ++yy)
        for (uint32_t xx = x0; xx < x1; ++xx) {
          const float* p = &out.rgba[(size_t(yy) * out.width + xx) * 4];
          sum += 0.2126 * p[0] + 0.7152 * p[1] + 0.0722 * p[2];
        }
      func[size_t(y) * dw + x] = (sum / double((y1 - y0) * (x1 - x0)) + 1e-6) * sinTheta;
    }
  }
  // CDF condicionales (por fila) y marginal
  out.conditionalCdf.assign(size_t(dh) * (dw + 1), 0.0f);
  std::vector<double> rowIntegral(dh, 0.0);
  for (uint32_t y = 0; y < dh; ++y) {
    double acc = 0.0;
    for (uint32_t x = 0; x < dw; ++x) acc += func[size_t(y) * dw + x];
    rowIntegral[y] = acc / dw;
    double run = 0.0;
    for (uint32_t x = 0; x < dw; ++x) {
      run += func[size_t(y) * dw + x];
      out.conditionalCdf[size_t(y) * (dw + 1) + x + 1] = float(acc > 0 ? run / acc : double(x + 1) / dw);
    }
    out.conditionalCdf[size_t(y) * (dw + 1) + dw] = 1.0f;
  }
  double total = 0.0;
  for (double r : rowIntegral) total += r;
  total /= dh;  // integral de func sobre [0,1]^2
  out.marginalCdf.assign(dh + 1, 0.0f);
  double run = 0.0;
  for (uint32_t y = 0; y < dh; ++y) {
    run += rowIntegral[y];
    out.marginalCdf[y + 1] = float(run / (total * dh));
  }
  out.marginalCdf[dh] = 1.0f;
  // pdf(u,v) = func / integral  (constante por celda)
  out.pdfUV.resize(func.size());
  for (size_t i = 0; i < func.size(); ++i) out.pdfUV[i] = float(func[i] / total);
  std::printf("[hdri] %s: %ux%u (distribución %ux%u)\n", path.c_str(), out.width, out.height, dw, dh);
  return true;
}

std::vector<std::pair<std::string, std::string>> bundledEnvironments(const std::string& exeDir) {
  std::vector<std::pair<std::string, std::string>> list;
  std::error_code ec;
  for (auto& e : std::filesystem::directory_iterator(u8path(exeDir) / "hdri", ec)) {
    if (!e.is_regular_file()) continue;
    std::string ext = pathToUtf8(e.path().extension());
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    if (ext == ".hdr") list.emplace_back(pathToUtf8(e.path().filename()), pathToUtf8(e.path()));
  }
  std::sort(list.begin(), list.end());
  return list;
}

std::string resolveEnvironmentPath(const std::string& exeDir, const std::string& nameOrPath) {
  auto bundled = bundledEnvironments(exeDir);
  if (nameOrPath.empty()) return bundled.empty() ? std::string() : bundled.front().second;
  for (auto& [name, path] : bundled)
    if (name == nameOrPath) return path;
  return nameOrPath;
}

}  // namespace mcrt
