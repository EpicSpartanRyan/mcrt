#pragma once
// PSD de pases junto al PNG exportado: luz en capas que se suman (sobreexponer lineal) + utilidades.
#include "renderer/PathTracer.h"

#include <string>

namespace mcrt {

struct PassCheck {
  float maxErr = 0.0f;  // |suma de pases - imagen acumulada|, máximo por canal
  float relErr = 0.0f;  // suma de |diferencias| / suma de |imagen|
};

// "foto.png" -> "foto_pases.psd"
std::string passesPsdPath(const std::string& pngPath);
// Lee los pases de 't' (ya trazado con enablePasses y con el post hecho) y escribe el PSD y, si exrPath no
// está vacío, el EXR multicapa (imagen principal = suma de los pases, HDR antes del tonemap)
bool exportPassesPsd(const VulkanContext& ctx, PathTracer& tracer, RenderTarget& t, const std::string& psdPath,
                     const std::string& exrPath, PassCheck& check, std::string& error);
// "foto.png" -> "foto_pases.exr"
std::string passesExrPath(const std::string& pngPath);

}  // namespace mcrt
