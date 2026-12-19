#pragma once
// Lectura de EXR (tinyexr): todos los canales a float, más el atributo de capas de Krita si lo hay.
#include <cstdint>
#include <string>
#include <vector>

namespace mcrt {

struct ExrImageData {
  uint32_t                        w = 0, h = 0;
  std::vector<std::string>        names;  // nombre de cada canal ("R", "Difuso directo.R", ...)
  std::vector<std::vector<float>> chans;  // w*h por canal
  std::string                     kritaLayers;  // "krita_layers_info" (XML) o vacío
  int channel(const std::string& name) const;  // índice o -1
};

bool readExr(const std::string& path, ExrImageData& out, std::string& error);

}  // namespace mcrt
