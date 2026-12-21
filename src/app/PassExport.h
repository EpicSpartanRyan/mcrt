#pragma once
// PSD de pases junto al PNG exportado: luz en capas que se suman (sobreexponer lineal) + utilidades.
#include "renderer/PathTracer.h"

#include <string>
#include <vector>

namespace mcrt {

// Cámara de la exportación, para los pases dof (máscara de enfoque) y oclusión ambiental (SSAO en CPU
// desde profundidad + normales guía). PARA CLAUDE: Bryan pidió empaquetar ambos en PSD/EXR el
// 2026-12-21; el dof es para reconstruir/ajustar el ratio de DOF en post con Lens Blur.
struct PassCamera {
  float     focusDistance = 20.0f;  // bloques en el eje de la cámara: ahí la máscara dof vale 0.5
  float     fovY = 60.0f;           // grados, para reconstruir posiciones de vista en el SSAO
  float     lensRadius = 0.0f;      // bloques (RenderSettings::lensRadius); 0 = DOF apagado, máscara plana 0.5
  float     apertureRatio = 1.0f;   // anamórfico: forma del bokeh, no cabe en una máscara escalar (ver .cpp)
  glm::vec3 right{1.0f, 0.0f, 0.0f}, up{0.0f, 1.0f, 0.0f}, forward{0.0f, 0.0f, -1.0f};  // mundo
};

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
// 'finalDofRgba' (opcional): si hay DOF, sale relleno con el PNG final CON desenfoque (RGBA flotante
// tonemapeado, w*h*4) compuesto en CPU desde los pases nitidos + profundidad, para guardarlo como PNG/JPG
// sin un segundo trace. Los pases PSD/EXR salen nitidos; el blur del PNG y la mascara dof son el mismo CoC.
bool exportPassesPsd(const VulkanContext& ctx, PathTracer& tracer, RenderTarget& t, const gpu::PostParams& pp,
                     const PassCamera& cam, const std::string& psdPath, const std::string& exrPath,
                     PassCheck& check, std::string& error, std::vector<float>* finalDofRgba = nullptr);
// "foto.png" -> "foto_pases.exr"
std::string passesExrPath(const std::string& pngPath);

}  // namespace mcrt
