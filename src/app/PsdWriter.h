#pragma once
// PSD de 32 bits por canal (RGB, lineal) con capas: lo abre Photoshop (y Krita) para componer pases.
#include <cstdint>
#include <string>
#include <vector>

namespace mcrt {

struct PsdLayer {
  std::string  name;           // UTF-8
  const float* rgb = nullptr;  // w*h*3, lineal
  char         blend[5] = "norm";  // "norm" normal, "lddg" sobreexponer lineal (añadir), "fsub" restar
  bool         visible = true;
  const float* alpha = nullptr;  // w*h opcional (nullptr = opaco); profundidad: cielo transparente
  const float* rgbPremult = nullptr;  // opcional: RGB ya multiplicado por alfa, solo para el EXR
                                      // (Krita avisa y altera pixeles con alfa 0 y color no nulo)
};

// Las capas van de abajo arriba. 'merged' (w*h*3) es la imagen compuesta que ven los lectores sin capas.
bool writePsd32(const std::string& path, uint32_t w, uint32_t h, const std::vector<PsdLayer>& layers,
                const float* merged, std::string& error);

}  // namespace mcrt
