#pragma once
// Traduce ajustes + cámara a los uniforms del path tracer y parámetros de post (compartido
// por la app interactiva y el modo headless).
#include "renderer/PathTracer.h"
#include "scene/Camera.h"
#include "ui/Settings.h"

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
};

gpu::FrameUniforms makeFrameUniforms(const FrameInputs& in);
gpu::PostParams    makePostParams(const RenderSettings& s, PostSource src);
glm::vec2          haltonJitter(uint32_t frame);   // en [-0.5, 0.5]

}  // namespace mcrt
