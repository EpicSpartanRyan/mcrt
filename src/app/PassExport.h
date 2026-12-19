#pragma once
// PSD de pases junto al PNG exportado: luz en capas que se suman (sobreexponer lineal) + utilidades.
#include "renderer/PathTracer.h"

#include <string>

namespace mcrt {

struct PassCheck {
  float maxErr = 0.0f;  // |suma de pases - imagen acumulada|, máximo por canal
  float relErr = 0.0f;  // suma de |diferencias| / suma de |imagen|
  bool  optix = false, bloom = false;  // se añadieron sus capas
  // Reconstrucción + look contra el PNG, en niveles de 0..255: port exacto del post y LUT .cube
  float lookExactMax = 0.0f, lookExactMean = 0.0f, lookLutMax = 0.0f, lookLutMean = 0.0f;
};

// "foto.png" -> "foto_pases.psd"
std::string passesPsdPath(const std::string& pngPath);
// Lee los pases de 't' (ya trazado con enablePasses y con el post hecho) y escribe el PSD y, si exrPath no
// está vacío, el EXR multicapa (imagen principal = suma de los pases, HDR antes del tonemap)
// 'pp' = los parámetros con los que se hizo el post del PNG (fuente, exposición, bloom, tonemapper...).
// Junto al EXR escribe también <base>_look.cube y <base>.ocio (el look del PNG para OCIO).
bool exportPassesPsd(const VulkanContext& ctx, PathTracer& tracer, RenderTarget& t, const gpu::PostParams& pp,
                     const std::string& psdPath, const std::string& exrPath, PassCheck& check, std::string& error);
// "foto.png" -> "foto_pases.exr"
std::string passesExrPath(const std::string& pngPath);

}  // namespace mcrt
