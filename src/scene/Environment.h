#pragma once
// Mapa de entorno HDRI (equirectangular, .hdr Radiance) con la distribución para muestrearlo
// por importancia (luminancia * sen(theta)), al estilo de Distribution2D de PBRT.
#include <cstdint>
#include <string>
#include <vector>

namespace mcrt {

struct EnvironmentData {
  std::string        path;
  uint32_t           width = 0, height = 0;
  std::vector<float> rgba;            // width*height*4, radiancia lineal
  uint32_t           distW = 0, distH = 0;
  std::vector<float> marginalCdf;     // distH + 1
  std::vector<float> conditionalCdf;  // distH * (distW + 1)
  std::vector<float> pdfUV;           // distW * distH: pdf en el espacio (u,v) de la distribución
};

bool loadEnvironmentHdr(const std::string& path, EnvironmentData& out, std::string& error);

// HDRI incluidos junto al ejecutable (carpeta hdri/): nombre de archivo -> ruta completa
std::vector<std::pair<std::string, std::string>> bundledEnvironments(const std::string& exeDir);
// "quarry_01_1k.hdr" (incluido), ruta absoluta, o vacío (= el primero incluido) -> ruta completa
std::string resolveEnvironmentPath(const std::string& exeDir, const std::string& nameOrPath);

}  // namespace mcrt
