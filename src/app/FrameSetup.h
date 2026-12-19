#pragma once
// Traduce ajustes + cámara a los uniforms del path tracer y parámetros de post (compartido
// por la app interactiva y el modo headless).
#include "renderer/PathTracer.h"
#include "scene/Camera.h"
#include "ui/Settings.h"

#include <string>

namespace mcrt {

struct FrameInputs {
  const RenderSettings* settings = nullptr;
  Camera                camera;
  float                 aspect = 16.0f / 9.0f;
  glm::mat4             prevViewProj{1.0f};
  bool                  accumulate = true;
  glm::vec2             jitter{0.0f};
  bool                  useJitter = false;
  int                   samplesPerFrame = 1;
  bool                  envLoaded = false;      // hay un HDRI cargado en el path tracer
  glm::vec2             envDist{1.0f, 1.0f};    // tamaño de su distribución de muestreo
  glm::vec3             sceneMin{0.0f}, sceneMax{0.0f};  // límites de la escena
  // Mundo esférico: centro bajo la cámara (modos de paseo: el suelo que pisas queda siempre arriba)
  // o, si no, bajo el pivote de la vista orbital (lo que se mira queda encima del planeta)
  bool                  curveAtEye = false;

};

// Enfoque fijo en un punto: su distancia en el eje de la cámara, como la mide el shader (en el mundo
// esférico, donde la cámara ve el punto curvado). <= 0 si el punto queda detrás de la cámara.
float focusPointDepth(const RenderSettings& s, const Camera& cam, bool curveActive, bool curveAtEye);

// Memoria de una exportación PNG, decidida antes de reservar nada. Bytes de VRAM.
struct ExportMemoryInput {
  uint64_t targetReduced = 0;   // target de exportación con ReSTIR reducido
  uint64_t targetOff = 0;       // target de exportación sin ReSTIR
  uint64_t optixExtra = 0;      // lo que OptiX crece al pasar al tamaño del PNG (0 si no se usa)
  uint64_t freeBytes = 0;       // VRAM libre según VK_EXT_memory_budget (0 = desconocida)
  bool     restirWanted = false;   // ReSTIR y emisivos activados en los ajustes
  bool     sceneHasLights = false; // la escena tiene triángulos emisivos
};
struct ExportMemoryPlan {
  bool         fits = false;
  RestirMemory restir = RestirMemory::Off;
  uint64_t     needBytes = 0;  // VRAM que necesita con esa elección (o sin ReSTIR, si no cabe)
  std::string  restirNote;     // qué se hizo con ReSTIR y por qué; contiene "AVISO:" si hay que avisar
};
// Prueba ReSTIR reducido, luego sin ReSTIR; si ni así cabe, fits = false.
ExportMemoryPlan planExportMemory(const ExportMemoryInput& in);
std::string      formatGB(uint64_t bytes);

gpu::FrameUniforms makeFrameUniforms(const FrameInputs& in);
gpu::PostParams    makePostParams(const RenderSettings& s, PostSource src);
// Umbral, suavidad y radio del bloom (PathTracer::recordPost completa el resto)
gpu::BloomParams   makeBloomParams(const RenderSettings& s);
glm::vec2          haltonJitter(uint32_t frame);   // en [-0.5, 0.5]

}  // namespace mcrt
